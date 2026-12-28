#include "core/bwsl_compiler_service.h"
#include <cassert>
#include <cstring>

using Mode = BWSL::VertexInputMode;

static void WriteShader(const std::filesystem::path& dir, const std::string& name, int gain,
                        bool reorder = false) {
    const char* streams = reorder ? "weight: float unused: float" : "unused: float weight: float";
    std::ofstream(dir / (name + ".bwsl")) << "pipeline " << name << R"( {
        resources { tint: float4 }
        attributes { position: float2 )" << streams << R"( }
        pass "Main" {
            use attributes { position, unused, weight }
            use resources { tint }
            vertex {
                output.position = float4(attributes.position, 0.0, 1.0);
                output.shade = attributes.weight;
            }
            fragment { output.color = resources.tint * input.shade * )" << gain << R"(.0; }
        }
    })";
}

static void WriteCompute(const std::filesystem::path& dir, unsigned gain) {
    std::ofstream(dir / "Pulse.bwsl") << R"(pipeline Pulse {
        resources { values: buffer<uint> result: buffer<uint> }
        pass "Run" {
            use resources { result, values }
            compute "Main" [4,2,2] {
                uint3 p = input.global_id;
                uint i = p.x + 8u * (p.y + 2u * p.z);
                resources.result[i] = resources.values[i] * )" << gain << R"(u + i;
            }
        }
    })";
}

static void Dispatch(id<MTLDevice> device, const MetalCompiledVariant& variant, u32 gain) {
    assert(variant.computeLib && !variant.vertexLib && !variant.fragmentLib);
    assert(!variant.computeSource.empty());
    NSString* entry = [NSString stringWithUTF8String:variant.functionName.c_str()];
    auto function = [variant.computeLib newFunctionWithName:entry];
    assert(function);
    NSError* error = nil;
    auto state = [device newComputePipelineStateWithFunction:function error:&error];
    if (!state) NSLog(@"%@", error);
    assert(state);
    u32 inputs[32];
    for (u32 i = 0; i < 32; ++i) inputs[i] = i * 7 + 5;
    auto source = [device newBufferWithBytes:inputs length:sizeof(inputs) options:MTLResourceStorageModeShared];
    auto result = [device newBufferWithLength:sizeof(inputs) options:MTLResourceStorageModeShared];
    std::memset(result.contents, 0xff, sizeof(inputs));
    auto queue = [device newCommandQueue];
    auto commands = [queue commandBuffer];
    auto encoder = [commands computeCommandEncoder];
    [encoder setComputePipelineState:state];
    const auto& core = *variant.coreVariant;
    assert(core.resources.size() == 2 && core.attributeBindings.empty());
    for (const auto& resource : core.resources) {
        assert(resource.name == "values" || resource.name == "result");
        [encoder setBuffer:(resource.name == "values" ? source : result) offset:0 atIndex:resource.binding];
    }
    [encoder dispatchThreadgroups:MTLSizeMake(2, 1, 1)
            threadsPerThreadgroup:MTLSizeMake(core.workgroupSizeX, core.workgroupSizeY, core.workgroupSizeZ)];
    [encoder endEncoding];
    [commands commit];
    [commands waitUntilCompleted];
    assert(commands.status == MTLCommandBufferStatusCompleted);
    auto actual = static_cast<const u32*>(result.contents);
    for (u32 i = 0; i < 32; ++i) assert(actual[i] == inputs[i] * gain + i);
}

template<class Bind>
static void DrawPixels(id<MTLDevice> device, const MetalCompiledVariant& variant,
                       const float (&expected)[4], Bind bind) {
    NSString* entry = [NSString stringWithUTF8String:variant.functionName.c_str()];
    auto* pipeline = [MTLRenderPipelineDescriptor new];
    pipeline.vertexFunction = [variant.vertexLib newFunctionWithName:entry];
    pipeline.fragmentFunction = [variant.fragmentLib newFunctionWithName:entry];
    assert(pipeline.vertexFunction && pipeline.fragmentFunction);
    pipeline.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    NSError* error = nil;
    auto state = [device newRenderPipelineStateWithDescriptor:pipeline error:&error];
    if (!state) NSLog(@"%@", error);
    assert(state);

    auto* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                                   width:2 height:2 mipmapped:NO];
    desc.storageMode = MTLStorageModePrivate;
    desc.usage = MTLTextureUsageRenderTarget;
    auto target = [device newTextureWithDescriptor:desc];
    auto* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = target;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;

    auto queue = [device newCommandQueue];
    auto commands = [queue commandBuffer];
    auto encoder = [commands renderCommandEncoderWithDescriptor:pass];
    [encoder setRenderPipelineState:state];
    bind(encoder);
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [encoder endEncoding];

    auto pixels = [device newBufferWithLength:512 options:MTLResourceStorageModeShared];
    auto blit = [commands blitCommandEncoder];
    [blit copyFromTexture:target sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
              sourceSize:MTLSizeMake(2, 2, 1) toBuffer:pixels destinationOffset:0
       destinationBytesPerRow:256 destinationBytesPerImage:512];
    [blit endEncoding];
    [commands commit];
    [commands waitUntilCompleted];
    assert(commands.status == MTLCommandBufferStatusCompleted);
    for (unsigned y = 0; y < 2; ++y) {
        auto row = static_cast<const float*>(pixels.contents) + y * 64;
        for (unsigned i = 0; i < 8; ++i) assert(row[i] == expected[i % 4]);
    }
}

static void Draw(id<MTLDevice> device, const MetalCompiledVariant& variant, float gain) {
    const float tint[] = {0.25f, 0.5f, 0.75f, 1};
    const float expected[] = {0.5f * gain, gain, 1.5f * gain, 2 * gain};
    DrawPixels(device, variant, expected, [&](id<MTLRenderCommandEncoder> encoder) {
        const float positions[] = {-1, -1, 3, -1, -1, 3};
        const float weights[] = {2, 2, 2};
        const auto& core = *variant.coreVariant;
        assert(core.attributeBindings.size() == 2 && core.resources.size() == 1);
        const auto base = core.attributeBindings[0].binding;
        if (variant.vertexMode == Mode::SeparateBuffers) {
            [encoder setVertexBytes:positions length:sizeof(positions) atIndex:base];
            [encoder setVertexBytes:weights length:sizeof(weights) atIndex:core.attributeBindings[1].binding];
        } else {
            const u32 offsets[] = {8, 0, 40};
            unsigned char packed[64]{};
            std::memcpy(packed + offsets[0], positions, sizeof(positions));
            std::memcpy(packed + offsets[2], weights, sizeof(weights));
            [encoder setVertexBytes:packed length:sizeof(packed) atIndex:base];
            [encoder setVertexBytes:offsets length:sizeof(offsets) atIndex:base + 1];
        }
        [encoder setFragmentBytes:tint length:sizeof(tint) atIndex:core.resources[0].binding];
    });
}

static void WriteTextureShader(const std::filesystem::path& dir) {
    // Keep the texture above Metal's highest sampler slot (15).
    std::ofstream source(dir / "Textured.bwsl");
    source << "pipeline Textured { resources { ";
    for (unsigned i = 0; i < 17; ++i) source << "pad" << i << ": float ";
    source << "images: texture2D[2] } pass \"Main\" { use resources { ";
    for (unsigned i = 0; i < 17; ++i) source << "pad" << i << ", ";
    source << R"(images }
        vertex {
            float2[3] triangle = {float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0)};
            output.position = float4(triangle[input.vertex_id], 0.0, 1.0);
        }
        fragment { output.color = sample(resources.images[1], float2(0.5)); }
    } })";
}

static void DrawTexture(id<MTLDevice> device, const MetalCompiledVariant& variant) {
    using Remap = BWSL::MiddlewareCompilationResult::BindingRemap;
    const auto& bindings = variant.bindingRemaps;
    assert(bindings.size() == 2);
    const auto& resource = variant.coreVariant->resources.at(0);
    assert(resource.binding == 17);
    const float expected[] = {1, 0, 1, 1};
    DrawPixels(device, variant, expected, [&](id<MTLRenderCommandEncoder> encoder) {
        for (const auto& binding : bindings) {
            assert(binding.stage == ShaderStage::Fragment && binding.count == 2);
            assert(binding.originalSet == resource.set && binding.originalBinding == resource.binding);
            if (binding.kind == Remap::Kind::Texture) {
                assert(binding.newBinding == 17);
                auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                             width:1 height:1 mipmapped:NO];
                desc.usage = MTLTextureUsageShaderRead;
                const uint8_t pixels[2][4] = {{0, 255, 0, 255}, {255, 0, 255, 255}};
                for (u32 i = 0; i < binding.count; ++i) {
                    auto texture = [device newTextureWithDescriptor:desc];
                    [texture replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0
                                 withBytes:pixels[i] bytesPerRow:4];
                    [encoder setFragmentTexture:texture atIndex:binding.newBinding + i];
                }
            } else {
                assert(binding.kind == Remap::Kind::Sampler && binding.newBinding == 0);
                auto sampler = [device newSamplerStateWithDescriptor:[MTLSamplerDescriptor new]];
                for (u32 i = 0; i < binding.count; ++i)
                    [encoder setFragmentSamplerState:sampler atIndex:binding.newBinding + i];
            }
        }
    });
}

int main(int argc, char** argv) {
    @autoreleasepool {
        assert(argc == 2);
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (!device) return 77;
        std::filesystem::path dir = argv[1];
        RenderConfig config;
        for (auto name : {"Stream", "StreamExtra", "Named"}) {
            WriteShader(dir, name, 1);
            config.passes.emplace_back().descriptor.pipelineName = name;
        }
        WriteTextureShader(dir);
        config.passes.emplace_back().descriptor.pipelineName = "Textured";
        WriteCompute(dir, 3);
        config.passes.emplace_back().descriptor.pipelineName = "Pulse";
        BWSLCompilerService service;
        service.Initialize(device, config, dir.string());
        auto* textured = service.GetOrCompileVariant("Textured", "Main", 0);
        assert(textured);
        DrawTexture(device, *textured);
        auto get = [&](Mode mode) {
            return service.GetOrCompileVariant("Stream", "Main", 7, mode);
        };
        auto* separate = get(Mode::SeparateBuffers);
        auto* unified = get(Mode::UnifiedWithOffsets);
        assert(separate && unified && separate != unified);
        assert(separate == get(Mode::SeparateBuffers));
        assert(unified->variantKey == unified->coreVariant->variantKey);
        Draw(device, *separate, 1);
        Draw(device, *unified, 1);
        auto* sibling = service.GetOrCompileVariant("StreamExtra", "Main", 7);
        assert(sibling);
        id<MTLLibrary> other = sibling->vertexLib;
        int callbacks = 0;
        service.SetPipelineUpdateCallback([&](const std::string& pipeline, const std::string& pass,
                                             id<MTLLibrary> vert, id<MTLLibrary> frag) {
            assert(pipeline == "Stream" && pass == "Main" && vert && frag);
            ++callbacks;
        });
        // A temporary edit that removes the pass must not publish stale
        // libraries or discard the requests needed for the following edit.
        std::ofstream(dir / "Stream.bwsl")
            << R"(pipeline Stream { pass "Other" { vertex { output.position = float4(1.0); } } })";
        service.HandleFileChange((dir / "Stream.bwsl").string());
        assert(callbacks == 0 && !get(Mode::SeparateBuffers));
        WriteShader(dir, "Stream", 3);
        service.HandleFileChange((dir / "Stream.bwsl").string());
        assert(callbacks == 2);
        separate = get(Mode::SeparateBuffers);
        unified = get(Mode::UnifiedWithOffsets);
        assert(separate && unified);
        Draw(device, *separate, 3);
        Draw(device, *unified, 3);
        assert(service.GetOrCompileVariant("StreamExtra", "Main", 7)->vertexLib == other);
        const std::vector<std::string> attributes{"weight", "position", "weight", "unrelated"};
        auto named = [&]() { return service.GetOrCompileVariant("Named", "Main", attributes); };
        auto* first = named();
        assert(first && first->attributeMask == 5 && first->coreVariant->attributeMask == 5);
        Draw(device, *first, 1);
        id<MTLLibrary> updated = nil;
        service.SetPipelineUpdateCallback([&](const std::string& pipeline, const std::string& pass,
                                             id<MTLLibrary> vert, id<MTLLibrary> frag) {
            assert(pipeline == "Named" && pass == "Main" && vert && frag && !updated);
            updated = vert;
        });
        WriteShader(dir, "Named", 2, true);
        service.HandleFileChange((dir / "Named.bwsl").string());
        auto* second = named();
        assert(second && second->attributeMask == 3 && second->vertexLib == updated);
        assert(second == service.GetOrCompileVariant("Named", "Main", 3));
        Draw(device, *second, 2);
        // The numeric and named requests currently share a library and
        // should publish only once. A second reorder separates them.
        updated = nil;
        WriteShader(dir, "Named", 4, true);
        service.HandleFileChange((dir / "Named.bwsl").string());
        assert(updated && named()->vertexLib == updated);
        NSMutableSet* libraries = [NSMutableSet set];
        service.SetPipelineUpdateCallback([&](const std::string& pipeline, const std::string& pass,
                                             id<MTLLibrary> vert, id<MTLLibrary> frag) {
            assert(pipeline == "Named" && pass == "Main" && vert && frag);
            [libraries addObject:vert];
        });
        WriteShader(dir, "Named", 5);
        service.HandleFileChange((dir / "Named.bwsl").string());
        auto* byName = named();
        auto* byMask = service.GetOrCompileVariant("Named", "Main", 3);
        assert(byName && byMask && byName != byMask && byName->attributeMask == 5);
        assert([libraries containsObject:byName->vertexLib] && [libraries containsObject:byMask->vertexLib]);
        Draw(device, *byName, 5);
        auto compute = [&]() { return service.GetOrCompileVariant("Pulse", "Run", 0); };
        auto* pulse = compute();
        assert(pulse && pulse == compute());
        Dispatch(device, *pulse, 3);
        int computeCallbacks = 0;
        service.SetComputeUpdateCallback([&](const std::string& pipeline, const std::string& pass,
                                             id<MTLLibrary> library) {
            assert(pipeline == "Pulse" && pass == "Run" && library);
            ++computeCallbacks;
        });
        std::ofstream(dir / "Pulse.bwsl") << R"(pipeline Pulse { pass "Run" {} })";
        service.HandleFileChange((dir / "Pulse.bwsl").string());
        assert(computeCallbacks == 0 && !compute());
        WriteCompute(dir, 5);
        service.HandleFileChange((dir / "Pulse.bwsl").string());
        assert(computeCallbacks == 1 && callbacks == 2);
        pulse = compute();
        assert(pulse);
        Dispatch(device, *pulse, 5);
        service.Shutdown();
        assert(!service.GetDevice());
        std::puts("Metal service: eight draws, two dispatches, cache separation and hot reload passed");
    }
}
