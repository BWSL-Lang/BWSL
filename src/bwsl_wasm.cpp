// BWSL WebAssembly Compiler Entry Point
// Made by Alexander Presthus
// https://github.com/apresthus/bwsl
// Compiles BWSL source to GLSL ES for browser-based shader playground
//
// Build with Emscripten:
//   emcc tools/bwsl_wasm.cpp tools/spirv_cross_wrapper.cpp \
//     -DUSE_SPIRV_CROSS_LIB -DBWSL_WASM \
//     -I. -I.. \
//     -s WASM=1 -s MODULARIZE=1 -s EXPORT_ES6=1 \
//     -s EXPORTED_FUNCTIONS='["_compile", "_getSymbols", "_getVersion", "_malloc", "_free"]' \
//     -s EXPORTED_RUNTIME_METHODS='["ccall", "cwrap", "UTF8ToString", "stringToUTF8", "lengthBytesUTF8", "FS"]' \
//     -s ALLOW_MEMORY_GROWTH=1 \
//     -O3 \
//     -o bwsl.js
//
// Usage from JavaScript:
//   const bwsl = await import('./bwsl.js');
//   const module = await bwsl.default();
//   const compile = module.cwrap('compile', 'string', ['string', 'string', 'string']);
//   const result = compile(bwslSource, "", flags);  // flags: "-source-file shader.bwsl", "-spv", "-internals", "-modules /path"
//                                                     // -spv emits generated SPIR-V sidecar artifacts.
//   const json = JSON.parse(result);
//   const getSymbols = module.cwrap('getSymbols', 'string', ['string', 'string', 'string']);
//   const symbols = getSymbols(bwslSource, "", flags);  // flags: "-modules /path"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <sstream>
#include <fstream>
#include <algorithm>

// SPIRV-Cross wrapper (compiled separately to avoid macro conflicts)
#ifdef USE_SPIRV_CROSS_LIB
namespace spirv_cross_wrapper {
    std::string CompileToMSL(const std::vector<uint32_t>& spirv);
    std::string CompileToHLSL(const std::vector<uint32_t>& spirv, int shaderModel);
    std::string CompileToGLSL(const std::vector<uint32_t>& spirv, int glslVersion, bool es);
}
#endif

// ============= Direct GLES Toggle =============
// Set to true to use direct IR->GLES backend (faster, bypasses SPIRV-Cross)
// Set to false to use SPIR-V + SPIRV-Cross path (more mature)
static constexpr bool USE_DIRECT_GLES = false;

// BWSL compiler includes (all standalone)
#include "version.h"
#include "phases/backends/spirv/bwsl_spirv_backend.h"
#include "phases/ir_generation/bwsl_ir_gen.h"
#include "phases/ir_lowering/bwsl_ir_lowering.h"
#include "phases/ir_generation/bwsl_ir_analysis.h"
#include "phases/control_flow/bwsl_cfg.h"
#include "phases/ssa/bwsl_ssa.h"
#include "phases/optimization/bwsl_constant_propagation.h"
#include "phases/optimization/bwsl_ir_edit.h"
#include "phases/optimization/bwsl_cse.h"
#include "phases/optimization/bwsl_split_structs.h"
#include "phases/parser/bwsl_parser_soa.h"
#include "core/bwsl_resource_reflection.h"
#include "core/bwsl_reflection_json.h"
#include "phases/lexing/bwsl_lexer.h"
#include "phases/evaluation/bwsl_eval_soa.h"
#include "phases/evaluation/bwsl_comptime_interpreter.h"
#include "core/bwsl_variant_system.h"
#include "core/bwsl_arena.h"
#include "core/bwsl_mem_pool.h"
#include "core/bwsl_render_config.h"
#include "phases/ir_generation/bwsl_compute_graph.h"
#include "phases/backends/gles/bwsl_gles_backend.h"

// Unity build: include all implementation files
#include "phases/lexing/bwsl_lexer.cpp"
#include "phases/parser/bwsl_parser_soa.cpp"
#include "phases/evaluation/bwsl_eval_soa.cpp"
#include "phases/evaluation/bwsl_comptime_interpreter.cpp"
#include "core/bwsl_module_cache.cpp"
#include "phases/ir_generation/bwsl_ir_gen.cpp"
#include "phases/ir_generation/bwsl_ir_analysis.cpp"
#include "phases/control_flow/bwsl_cfg.cpp"
#include "phases/control_flow/bwsl_quad_divergence.cpp"
#include "phases/ssa/bwsl_ssa.cpp"
#include "phases/optimization/bwsl_ir_edit.cpp"
#include "phases/optimization/bwsl_cse.cpp"
#include "phases/optimization/bwsl_split_structs.cpp"
#include "phases/optimization/bwsl_constant_propagation.cpp"
#include "phases/backends/spirv/bwsl_spirv_backend.cpp"
#include "phases/ir_generation/bwsl_compute_graph.cpp"
#include "core/bwsl_variant_system.cpp"
#include "core/bwsl_custom_type_registry.cpp"
#include "phases/backends/gles/bwsl_gles_backend.cpp"

#include "bwsl_tool_common.h"

using namespace BWSL;
using namespace BWSL::IR;
using namespace BWSL::ToolCommon;

// --optimizations of the compile() call in progress.
static OptimizationSet g_optimizations = Optimizations::Default();

// ============= Helper Functions =============

static const char* PixelFormatToString(PixelFormat format) {
    switch (format) {
        case PixelFormat::RGBA8Unorm: return "RGBA8Unorm";
        case PixelFormat::RGBA16Float: return "RGBA16Float";
        case PixelFormat::RGBA32Float: return "RGBA32Float";
        case PixelFormat::Depth32Float: return "Depth32Float";
        case PixelFormat::RG16Float: return "RG16Float";
        default: return "RGBA8Unorm";
    }
}

static const char* AccessModeToString(BWSL::ResourceAccessMode mode) {
    switch (mode) {
        case BWSL::ResourceAccessMode::ReadOnly: return "readonly";
        case BWSL::ResourceAccessMode::ReadWrite: return "readwrite";
        case BWSL::ResourceAccessMode::WriteOnly: return "writeonly";
        default: return "readonly";
    }
}

static const char* BarrierTypeToString(BarrierType type) {
    switch (type) {
        case BarrierType::BufferWriteToRead: return "BufferWriteToRead";
        case BarrierType::BufferWriteToVertex: return "BufferWriteToVertex";
        case BarrierType::ImageWriteToSample: return "ImageWriteToSample";
        case BarrierType::ImageWriteToStorage: return "ImageWriteToStorage";
        default: return "None";
    }
}

static std::string EscapeJsonString(const std::string& str) {
    return ReflectionJson::EscapeJsonString(str);
}

static std::string SanitizeOutputStemPart(const std::string& part, const std::string& fallback) {
    std::string sanitized;
    sanitized.reserve(part.size());
    for (unsigned char ch : part) {
        if ((ch >= 'a' && ch <= 'z') ||
            (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') ||
            ch == '_' || ch == '-' || ch == '.') {
            sanitized.push_back(static_cast<char>(ch));
        } else if (!sanitized.empty() && sanitized.back() != '_') {
            sanitized.push_back('_');
        }
    }

    while (!sanitized.empty() && sanitized.front() == '.') {
        sanitized.erase(sanitized.begin());
    }
    while (!sanitized.empty() && sanitized.back() == '_') {
        sanitized.pop_back();
    }

    return sanitized.empty() ? fallback : sanitized;
}

static std::string StemFromPath(const std::string& path) {
    if (path.empty() || path == "<stdin>") {
        return "shader";
    }

    size_t start = path.find_last_of("/\\");
    std::string name = (start == std::string::npos) ? path : path.substr(start + 1);
    size_t dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
        name = name.substr(0, dot);
    }

    return SanitizeOutputStemPart(name, "shader");
}

static const char* StageFileExtension(ShaderStage stage) {
    if (stage == ShaderStage::Vertex) return "vert";
    if (stage == ShaderStage::Fragment) return "frag";
    if (stage == ShaderStage::Compute) return "comp";
    return "glsl";
}

static const char* StageNameForJson(ShaderStage stage) {
    if (stage == ShaderStage::Vertex) return "vertex";
    if (stage == ShaderStage::Fragment) return "fragment";
    if (stage == ShaderStage::Compute) return "compute";
    return "unknown";
}

static std::string BuildPassOutputStem(const std::string& baseName,
                                       const std::string& passName,
                                       const std::string& passFallbackName,
                                       u32 passCount) {
    if (passCount <= 1) {
        return SanitizeOutputStemPart(baseName, "shader");
    }

    std::string passPart = SanitizeOutputStemPart(passName, passFallbackName);
    return SanitizeOutputStemPart(baseName, "shader") + "_" + passPart;
}

static std::string BuildStageOutputFileName(const std::string& outputStem,
                                            ShaderStage stage) {
    return outputStem + "." + StageFileExtension(stage);
}

static bool CanUseDirectGLESFallback(const IRProgram& program, ShaderStage stage) {
    if (!GLES::SupportsLocalPointers(program) || GLES::UnsupportedFeatureError(program)) return false;
    for (u32 i = 0; i < program.instructionCount; i++) {
        IR::OpCode op = static_cast<IR::OpCode>(program.opcodes[i]);
        switch (op) {
            case IR::OP_LOAD_BUFFER:
            case IR::OP_STORE_BUFFER:
            case IR::OP_LOAD_SHARED:
            case IR::OP_STORE_SHARED:
            case IR::OP_BARRIER:
            case IR::OP_MEM_FENCE:
                return false;
            case IR::OP_ATOMIC_ADD:
            case IR::OP_ATOMIC_SUB:
            case IR::OP_ATOMIC_MIN:
            case IR::OP_ATOMIC_MAX:
            case IR::OP_ATOMIC_AND:
            case IR::OP_ATOMIC_OR:
            case IR::OP_ATOMIC_XOR:
            case IR::OP_ATOMIC_XCHG:
            case IR::OP_ATOMIC_CMP_XCHG:
                return false;
            default:
                break;
        }
    }
    (void)stage;
    return true;
}

static std::string EmitDirectGLES(IRProgram& program,
                                  CFG* cfgPtr,
                                  ShaderStage stage,
                                  const PassData& pass,
                                  const RenderConfig& renderConfig,
                                  IRAnalysis& analysis,
                                  IR::PassVaryingContext* varyingContext,
                                  const ShaderStageData* shaderStageData,
                                  const char* sourceBase,
                                  const AST& ast, NodeRef pipelineRef) {
    if (!CanUseDirectGLESFallback(program, stage)) {
        return {};
    }

    Memory::BWEMemoryArena glesArena;
    const size_t glesScratchBytes = std::max<size_t>(128 * 1024,
        static_cast<size_t>(program.registerCount) * sizeof(GLES::RegInfo) +
        program.structTypeCount + 128);
    std::vector<char> glesMem(glesScratchBytes);
    glesArena.Initialize(glesMem.data(), glesMem.size());
    glesArena.EnableGrowth(glesScratchBytes);

    GLES::GLESBuilder glesBuilder;
    glesBuilder.Initialize(&glesArena, sourceBase, &program, cfgPtr, stage,
                           &pass, &renderConfig, &analysis, varyingContext);
    glesBuilder.optimizations = g_optimizations;
    if (!pipelineRef.IsNull()) {
        const PipelineData& pipeline = ast.GetPipeline(pipelineRef);
        for (u32 i = 0; i < pipeline.attributes.count; i++) {
            const AttributeDeclData& attribute = ast.GetAttributeDecl(pipeline.attributes[i]);
            glesBuilder.SetAttributeName(attribute.attributeIndex, attribute.name);
        }
    }
    if (stage == ShaderStage::Compute && shaderStageData) {
        glesBuilder.SetComputeWorkgroupSize(shaderStageData->workgroupSizeX,
                                            shaderStageData->workgroupSizeY,
                                            shaderStageData->workgroupSizeZ);
    }
    std::string_view glesOutput = glesBuilder.Emit();
    return std::string(glesOutput);
}

// Simple SPIR-V text dump (since we can't run spirv-dis in WASM)
static std::string DumpSpirvToString(const std::vector<u32>& spirv) {
    std::ostringstream out;
    out << "; SPIR-V Binary (" << spirv.size() << " words)\n";
    out << "; Magic: 0x" << std::hex << spirv[0] << std::dec << "\n";
    if (spirv.size() > 1) out << "; Version: " << ((spirv[1] >> 16) & 0xFF) << "." << ((spirv[1] >> 8) & 0xFF) << "\n";
    if (spirv.size() > 2) out << "; Generator: 0x" << std::hex << spirv[2] << std::dec << "\n";
    if (spirv.size() > 3) out << "; Bound: " << spirv[3] << "\n";
    out << "\n; Raw words (first 100):\n";
    for (size_t i = 0; i < std::min(spirv.size(), (size_t)100); i++) {
        out << "  [" << i << "] 0x" << std::hex << spirv[i] << std::dec << "\n";
    }
    if (spirv.size() > 100) {
        out << "  ... (" << (spirv.size() - 100) << " more words)\n";
    }
    return out.str();
}

static std::string ResolveOutputName(const ArenaString& value,
                                     const char* sourceBase,
                                     const std::string& fallback) {
    if (!value.isHashOnly() && sourceBase) {
        return std::string(value.view(sourceBase));
    }

    std::string lookup = value.ToString(sourceBase);
    if (lookup.find("<hash:") == std::string::npos) {
        return lookup;
    }

    std::string reversed = ReverseLookup::GetString(value.nameHash);
    if (!reversed.empty()) {
        return reversed;
    }

    return fallback;
}

using NameBindingEntry = std::pair<std::string, u32>;

static void SortNameBindingEntries(std::vector<NameBindingEntry>& entries) {
    std::sort(entries.begin(), entries.end(),
              [](const NameBindingEntry& lhs, const NameBindingEntry& rhs) {
                  if (lhs.second != rhs.second) return lhs.second < rhs.second;
                  return lhs.first < rhs.first;
              });
}

static std::vector<NameBindingEntry> CollectWebGLUniformEntries(
    const std::vector<ReflectedResourceBinding>& resources,
    ShaderStage stage) {
    std::vector<NameBindingEntry> entries;
    const u8 stageMask = SymbolTable::ShaderStageToBit(stage);
    for (const ReflectedResourceBinding& resource : resources) {
        if (resource.type != ResourceBinding::UniformBuffer ||
            (resource.stages & stageMask) == 0 ||
            resource.set != 0) {
            continue;
        }
        entries.emplace_back(resource.name, resource.binding);
    }
    SortNameBindingEntries(entries);
    return entries;
}

static std::vector<NameBindingEntry> CollectWebGLSamplerEntries(
    const std::vector<ReflectedResourceBinding>& resources,
    ShaderStage stage) {
    std::vector<NameBindingEntry> entries;
    const u8 stageMask = SymbolTable::ShaderStageToBit(stage);
    for (const ReflectedResourceBinding& resource : resources) {
        if (resource.type != ResourceBinding::Texture ||
            (resource.stages & stageMask) == 0 ||
            resource.set != 0) {
            continue;
        }
        entries.emplace_back(resource.name, resource.binding);
    }
    SortNameBindingEntries(entries);
    return entries;
}

static void AppendNameBindingMap(std::ostringstream& json,
                                 const char* label,
                                 const std::vector<NameBindingEntry>& entries) {
    json << "\"" << label << "\":{";
    for (size_t i = 0; i < entries.size(); i++) {
        if (i > 0) json << ",";
        json << "\"" << EscapeJsonString(entries[i].first) << "\":" << entries[i].second;
    }
    json << "}";
}

static void AppendResourceReflectionJson(std::ostringstream& json,
                                         const std::vector<ReflectedResourceBinding>& resources) {
    ReflectionJson::AppendCompactResourceReflectionJson(json, resources);
}

static void AppendWebGLStageJson(std::ostringstream& json,
                                 ShaderStage stage,
                                 const AST* ast,
                                 const PipelineData* pipeline,
                                 const PassData* pass,
                                 const char* sourceBase,
                                 const std::vector<ReflectedResourceBinding>& resources) {
    if (stage == ShaderStage::Vertex) {
        json << "\"vertex\":{";
        json << "\"attributes\":{";
        if (ast && pipeline && pass) {
            bool firstAttribute = true;
            for (u32 i = 0; i < pipeline->attributes.count; i++) {
                const AttributeDeclData& attributeDecl = ast->GetAttributeDecl(pipeline->attributes[i]);
                bool isUsedByPass = false;
                for (u32 usedIdx = 0; usedIdx < pass->usedAttributes.count; usedIdx++) {
                    if (pass->usedAttributes[usedIdx].nameHash == attributeDecl.name.nameHash) {
                        isUsedByPass = true;
                        break;
                    }
                }

                if (!isUsedByPass) continue;

                if (!firstAttribute) json << ",";
                json << "\""
                     << EscapeJsonString(ResolveArenaString(attributeDecl.name, sourceBase))
                     << "\":" << static_cast<u32>(attributeDecl.attributeIndex);
                firstAttribute = false;
            }
        }
        json << "},";
        AppendNameBindingMap(json, "uniforms", CollectWebGLUniformEntries(resources, stage));
        json << ",";
        AppendNameBindingMap(json, "samplers", CollectWebGLSamplerEntries(resources, stage));
        json << "}";
        return;
    }

    if (stage == ShaderStage::Fragment) {
        json << "\"fragment\":{";
        AppendNameBindingMap(json, "uniforms", CollectWebGLUniformEntries(resources, stage));
        json << ",";
        AppendNameBindingMap(json, "samplers", CollectWebGLSamplerEntries(resources, stage));
        json << "}";
        return;
    }

    json << "\"compute\":{";
    AppendNameBindingMap(json, "uniforms", CollectWebGLUniformEntries(resources, stage));
    json << ",";
    AppendNameBindingMap(json, "samplers", CollectWebGLSamplerEntries(resources, stage));
    json << "}";
}

static void AppendFilePrefix(std::ostringstream& json,
                             bool& firstFile,
                             const std::string& fileName,
                             const std::string& passName,
                             ShaderStage stage,
                             const char* kind) {
    if (!firstFile) json << ",";
    firstFile = false;
    json << "{\"name\":\"" << EscapeJsonString(fileName) << "\",";
    json << "\"kind\":\"" << kind << "\",";
    json << "\"pass\":\"" << EscapeJsonString(passName) << "\",";
    json << "\"stage\":\"" << StageNameForJson(stage) << "\"";
}

static void AppendSourceFileJson(std::ostringstream& json,
                                 bool& firstFile,
                                 const std::string& fileName,
                                 const std::string& passName,
                                 ShaderStage stage,
                                 const std::string& source) {
    AppendFilePrefix(json, firstFile, fileName, passName, stage, "gles");
    json << ",\"source\":\"" << EscapeJsonString(source) << "\"}";
}

static void AppendWebGLSidecarFileJson(std::ostringstream& json,
                                       bool& firstFile,
                                       const std::string& fileName,
                                       const std::string& passName,
                                       ShaderStage stage,
                                       const AST* ast,
                                       const PipelineData* pipeline,
                                       const PassData* pass,
                                       const char* sourceBase,
                                       const std::vector<ReflectedResourceBinding>& resources) {
    AppendFilePrefix(json, firstFile, fileName, passName, stage, "webglSidecar");
    json << ",\"json\":{";
    AppendWebGLStageJson(json, stage, ast, pipeline, pass, sourceBase, resources);
    json << "}}";
}

static void AppendSpirvFileJson(std::ostringstream& json,
                                bool& firstFile,
                                const std::string& fileName,
                                const std::string& passName,
                                ShaderStage stage,
                                const std::vector<u32>& spirv) {
    AppendFilePrefix(json, firstFile, fileName, passName, stage, "spirv");
    json << ",\"words\":[";
    for (size_t i = 0; i < spirv.size(); i++) {
        if (i > 0) json << ",";
        json << spirv[i];
    }
    json << "]}";
}

// ============= Shader Compilation =============

struct ShaderOutput {
    bool success = false;
    std::string vertexGlsl;
    std::string fragmentGlsl;
    std::string computeGlsl;
    std::string error;
    IRAnalysis analysis{};
    std::vector<ExplicitSamplerUse> explicitSamplerUses;
    std::vector<u32> spirv;

    // Internals for -internals flag
    std::string irDump;
    std::string spirvDis;
};

static ShaderOutput CompileShaderStage(
    const CompilationContext& context,
    const Parser& parser,
    const PassData& pass,
    ShaderStage stage,
    const RenderConfig& renderConfig,
    NodeRef pipelineRef,
    PassVaryingContext* varyingContext,
    const char* sourceBase,
    bool captureInternals = false,
    DiagnosticStream* diagnostics = nullptr  // Receives the stage's warnings
) {
    ShaderOutput output;

    // Get shader body
    NodeRef shaderBody;
    const ShaderStageData* shaderStageData = nullptr;
    if (stage == ShaderStage::Vertex) {
        if (pass.vertexShader.IsNull()) {
            output.error = "No vertex shader in pass";
            return output;
        }
        shaderStageData = &context.ast.GetShaderStage(pass.vertexShader);
        shaderBody = shaderStageData->body;
    } else if (stage == ShaderStage::Fragment) {
        if (pass.fragmentShader.IsNull()) {
            output.error = "No fragment shader in pass";
            return output;
        }
        shaderStageData = &context.ast.GetShaderStage(pass.fragmentShader);
        shaderBody = shaderStageData->body;
    } else if (stage == ShaderStage::Compute) {
        if (pass.computeShader.IsNull()) {
            output.error = "No compute shader in pass";
            return output;
        }
        shaderStageData = &context.ast.GetShaderStage(pass.computeShader);
        shaderBody = shaderStageData->body;
    } else {
        output.error = "Unsupported shader stage";
        return output;
    }

    // Lower to IR
    IRMemoryPool irPool;
    IRLowering lowering;
    lowering.Initialize(&irPool, const_cast<SymbolTableData*>(&parser.symbolTable),
                        const_cast<AST*>(&context.ast), sourceBase);
    lowering.currentStage = stage;
    lowering.optimizations = g_optimizations;
    lowering.currentPipeline = pipelineRef;
    lowering.currentPassData = &pass;
    lowering.currentPassVaryings = varyingContext;
    lowering.diagnosticStream = diagnostics;

    lowering.LowerGlobalArrayConstants(shaderBody, pass);
    lowering.LowerPassConstants(pass);

    const BlockData& block = context.ast.GetBlock(shaderBody);
    for (u32 i = 0; i < block.statements.count; i++) {
        lowering.LowerStatement(block.statements[i]);
    }

    if (lowering.hadError) {
        output.error = "IR lowering failed";
        for (const auto& diagnostic : lowering.diagnostics) output.error += "\n" + diagnostic;
        return output;
    }
    if (stage == ShaderStage::Vertex && varyingContext) {
        varyingContext->vertexStageLowered = true;
    }

    // Ensure return
    if (lowering.program.instructionCount == 0 ||
        lowering.program.opcodes[lowering.program.instructionCount - 1] != OP_RET) {
        lowering.builder.EmitInstruction(OP_RET, 0, 0);
    }
    if (Optimizations::IsEnabled(g_optimizations, OptimizationId::SPLIT_STRUCTS)) {
        Optimization::SplitLocalStructs(&lowering.builder);
    }

    // CFG/SSA for control flow
    Memory::BWEMemoryArena cfgArena;
    // Match the native compiler's CFG/SSA budget without consuming the
    // constrained WebAssembly stack. Selected-arm expressions add blocks.
    const size_t stageScratchBytes = std::max<size_t>(512 * 1024,
        static_cast<size_t>(lowering.program.instructionCount) * 512);
    std::vector<char> cfgMem(stageScratchBytes);
    cfgArena.Initialize(cfgMem.data(), cfgMem.size());
    cfgArena.EnableGrowth(stageScratchBytes);

    CFGBuilder cfgBuilder;
    CFG* cfgPtr = nullptr;

    bool hasControlFlow = false;
    for (u32 i = 0; i < lowering.program.instructionCount; i++) {
        u16 op = lowering.program.opcodes[i];
        if (op == OP_BRANCH || op == OP_JUMP || op == OP_SWITCH) {
            hasControlFlow = true;
            break;
        }
    }

    if (hasControlFlow) {
        cfgBuilder.Init(&lowering.program, &cfgArena);
        cfgBuilder.Build();
        cfgPtr = &cfgBuilder.cfg;

        if (cfgBuilder.cfg.blockCount > 1) {
            if (!SSA::ConvertToSSA(&lowering.program, &cfgBuilder.cfg, &cfgBuilder, &cfgArena)) {
                NodeRef node;
                node.packed = lowering.program.ssaFailureSourceNode;
                lowering.ReportErrorAt(node, "SSA register limit exceeded (32764 registers). Split or simplify the shader.\n");
                output.error = lowering.diagnostics.back();
                return output;
            }
        }
    }

    auto constantError = Optimization::PropagateConstants(&lowering.builder, cfgPtr, g_optimizations);
    if (constantError.message) {
        NodeRef node;
        node.packed = constantError.sourceNode;
        lowering.ReportErrorAt(node, constantError.message);
        output.error = lowering.diagnostics.back();
        return output;
    }
    if (stage == ShaderStage::Fragment) {
        WarnAboutDivergentDerivatives(lowering, cfgPtr, &cfgArena);
    }

    // Generate SPIR-V
    Memory::BWEMemoryArena spirvArena;
    std::vector<char> spirvMem(stageScratchBytes);
    spirvArena.Initialize(spirvMem.data(), spirvMem.size());
    spirvArena.EnableGrowth(stageScratchBytes);

    SPIRVBuilder builder;
    builder.Initialize(&spirvArena, &lowering.program, stage,
                       const_cast<SymbolTableData*>(&parser.symbolTable), cfgPtr);
    if (stage == ShaderStage::Compute && shaderStageData) {
        builder.SetComputeWorkgroupSize(shaderStageData->workgroupSizeX,
                                        shaderStageData->workgroupSizeY,
                                        shaderStageData->workgroupSizeZ);
    }

    // Use interleaved vertex inputs for WebGL compatibility
    SPIRVBuilder::VertexPullingConfig vpConfig;
    vpConfig.mode = SPIRVBuilder::VertexInputMode::Interleaved;
    vpConfig.baseBufferBinding = 0;
    vpConfig.descriptorSet = 0;
    builder.SetVertexPullingConfig(vpConfig);
    builder.SetUseStd430Padding(true);  // For GLSL ES compatibility
    builder.SetOptimizations(g_optimizations);
    // Translated to GLSL ES by SPIRV-Cross
    builder.SetPhiVariables(Optimizations::IsEnabled(g_optimizations, OptimizationId::PHI_VARIABLES));
    if (varyingContext) {
        for (u32 i = 0; i < varyingContext->count; i++) {
            builder.SetVaryingName(varyingContext->varyings[i].slot,
                                   varyingContext->varyings[i].name);
        }
    }
    if (!pipelineRef.IsNull()) {
        const PipelineData& pipelineData = context.ast.GetPipeline(pipelineRef);
        for (u32 i = 0; i < pipelineData.attributes.count; i++) {
            if (pipelineData.attributes[i].Type() != ASTNodeType::ATTRIBUTE_DECL) continue;
            const AttributeDeclData& attr = context.ast.GetAttributeDecl(pipelineData.attributes[i]);
            builder.SetAttributeName(attr.attributeIndex, attr.name);
        }
    }

    builder.EmitFunction();
    std::vector<u32> spirv = builder.Finalize();
    AnalyzeIR(&output.analysis, &lowering.program);
    output.explicitSamplerUses = CollectExplicitSamplerUses(lowering.program, stage);

    if (spirv.size() <= 5) {
        output.error = "SPIR-V generation failed";
        return output;
    }
    output.spirv = spirv;

    // Capture internals if requested (after SSA for final IR form)
    if (captureInternals) {
        output.irDump = DumpIRToString(lowering.program);
        output.spirvDis = DumpSpirvToString(spirv);
    }

    // Cross-compile to GLSL ES 300
    std::string glslSource;

    // Use direct GLES backend when requested, or as a fallback for ES constructs
    // SPIRV-Cross cannot emit in the no-exceptions WASM build.
    if constexpr (USE_DIRECT_GLES) {
        glslSource = EmitDirectGLES(lowering.program, cfgPtr, stage, pass,
                                    renderConfig, output.analysis, varyingContext,
                                    shaderStageData, sourceBase, context.ast, pipelineRef);
        if (glslSource.empty()) {
            output.error = "Direct GLES generation failed";
            return output;
        }
    } else {
        // Original SPIRV-Cross path
#ifdef USE_SPIRV_CROSS_LIB
        std::vector<uint32_t> spirvData(spirv.begin(), spirv.end());

        if (stage == ShaderStage::Vertex || stage == ShaderStage::Fragment) {
            // Varyings carry their v_<name> OpNames from the SPIR-V backend.
            glslSource = spirv_cross_wrapper::CompileToGLSL(spirvData, 300, true);
        } else if (stage == ShaderStage::Compute) {
            glslSource = spirv_cross_wrapper::CompileToGLSL(spirvData, 310, true);
        }

        if (glslSource.empty() || glslSource.find("error:") == 0) {
            std::string fallback = EmitDirectGLES(lowering.program, cfgPtr, stage, pass,
                                                  renderConfig, output.analysis, varyingContext,
                                                  shaderStageData, sourceBase, context.ast, pipelineRef);
            if (!fallback.empty()) {
                glslSource = fallback;
            }
        }
#else
        output.error = "SPIRV-Cross not available (USE_SPIRV_CROSS_LIB not defined)";
        return output;
#endif
    }

    if (glslSource.empty() || glslSource.find("error:") == 0) {
        output.error = glslSource.empty() ? "GLSL ES compilation failed" : glslSource;
        return output;
    }

    if (stage == ShaderStage::Vertex) {
        output.vertexGlsl = glslSource;
    } else if (stage == ShaderStage::Fragment) {
        output.fragmentGlsl = glslSource;
    } else if (stage == ShaderStage::Compute) {
        output.computeGlsl = glslSource;
    }

    output.success = true;
    return output;
}

// ============= Main Compile Function =============

// Keep parser and semantic diagnostics tied to the file that supplied the
// token. Imported module offsets do not belong to the main source buffer.
// A diagnostic without a file is in `source`; `defaultFile` names it.
static std::string BuildNameDiagnosticsArrayJson(const DiagnosticStream& diagnostics,
                                                const std::string& source,
                                                const std::string& sourceFileName,
                                                bool errorsOnly = false,
                                                const std::string& defaultFile = "") {
    std::string json = "[";
    bool first = true;
    for (u32 i = 0; i < diagnostics.Count(); i++) {
        if (errorsOnly && diagnostics.GetSeverity(i) != DiagnosticSeverity::Error) continue;
        if (!first) json += ",";
        first = false;
        const std::string file = diagnostics.GetFile(i).empty() ? defaultFile : diagnostics.GetFile(i);
        json += "{\"severity\":\"" + std::string(DiagnosticStream::SeverityName(diagnostics.GetSeverity(i))) +
                "\",\"message\":\"" + EscapeJsonString(diagnostics.FormatMessage(i)) +
                "\",\"file\":\"" + EscapeJsonString(file) + "\"";
        if (DiagnosticSpan::HasAll(diagnostics.spanFlags[i], DiagnosticSpan::HasLocationFlag)) {
            json += ",\"line\":" + std::to_string(diagnostics.lines[i]) +
                    ",\"column\":" + std::to_string(diagnostics.columns[i]);
            if (DiagnosticSpan::HasAll(diagnostics.spanFlags[i], DiagnosticSpan::HasEndLocationFlag)) {
                json += ",\"endLine\":" + std::to_string(diagnostics.endLines[i]) +
                        ",\"endColumn\":" + std::to_string(diagnostics.endColumns[i]);
            }
            std::string contents = source;
            if (!file.empty() && file != sourceFileName) {
                std::ifstream input(file);
                contents.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
            }
            std::istringstream input(contents);
            std::vector<std::string> lines;
            for (std::string line; std::getline(input, line);) lines.push_back(line);
            const u32 line = diagnostics.lines[i];
            const u32 column = diagnostics.columns[i];
            if (line > 0 && line <= lines.size() && column > 0 && column <= lines[line - 1].size() &&
                diagnostics.endLines[i] == line && diagnostics.endColumns[i] >= column) {
                json += ",\"token\":\"" + EscapeJsonString(lines[line - 1].substr(
                    column - 1, diagnostics.endColumns[i] - column)) + "\"";
            }
            json += ",\"context\":[";
            bool firstLine = true;
            for (u32 n = line > 1 ? line - 1 : 1; n <= line + 1 && n <= lines.size(); n++) {
                if (!firstLine) json += ",";
                firstLine = false;
                json += "\"" + EscapeJsonString(lines[n - 1]) + "\"";
            }
            json += "]";
        }
        json += "}";
    }
    return json + "]";
}

static std::string BuildNameDiagnosticsJson(const DiagnosticStream& diagnostics,
                                           const std::string& source,
                                           const std::string& sourceFileName) {
    return "{\"success\":false,\"errors\":" +
        BuildNameDiagnosticsArrayJson(diagnostics, source, sourceFileName, true) +
        ",\"diagnostics\":" + BuildNameDiagnosticsArrayJson(diagnostics, source, sourceFileName) + "}";
}

static std::string CompileToJson(const char* bwslSource,
                                 const char* rcfgSource,
                                 bool emitInternals = false,
                                 bool emitSpirv = false,
                                 const std::string& sourceFileName = {},
                                 const std::vector<std::string>& modulePaths = {},
                                 const std::vector<VariantOverride>& variantOverrides = {},
                                 bool dumpVariantSpace = false) {
    (void)rcfgSource;
    std::string source(bwslSource);

    // Set up module search paths from flags
    BWSL::ClearModuleSearchPaths();
    for (const auto& path : modulePaths) {
        BWSL::AddModuleSearchPath(path);
    }

    // Parse BWSL source
    CompilationContext context;
    TokenStream stream;
    stream.Init(&context.arena, source.c_str(), source.length());
    Lexer lexer(source, stream);
    lexer.Tokenize();
    Parser parser;
    parser.Init(&lexer, &stream, &context);
    parser.currentSourceName = sourceFileName;

    parser.ParseDocument();

    if (parser.hadError) {
        return BuildNameDiagnosticsJson(context.Diag(), source, sourceFileName);
    }

    parser.DiagnoseShadowing();

    if (context.root.IsValid()) {
        std::string variantResolveError;
        if (!parser.ResolveVariants(context.root, &variantResolveError)) {
            std::string msg = !variantResolveError.empty() ? variantResolveError : "Variant resolution failed";
            return "{\"success\":false,\"errors\":[\"" + EscapeJsonString(msg) + "\"]}";
        }
    }

    std::string comptimeError;
    if (!BWSL::Comptime::RunComptimeInterpreter(&context, &parser, context.root, &comptimeError)) {
        std::string msg = !comptimeError.empty() ? comptimeError : "Comptime interpretation failed";
        return "{\"success\":false,\"errors\":[\"" + EscapeJsonString(msg) + "\"]}";
    }

    if (!parser.ValidateNames()) {
        return BuildNameDiagnosticsJson(context.Diag(), source, sourceFileName);
    }

    if (context.ast.pipelines.count == 0) {
        return "{\"success\":false,\"errors\":[\"No pipeline found in source\"]}";
    }

    NodeRef originalPipelineRef = context.root;
    parser.ResolveShaderStages(originalPipelineRef);

    VariantSelectionData variantSelection;
    VariantReflectionData variantReflection;
    std::string variantError;

    if (!parser.BuildVariantSelection(originalPipelineRef, nullptr, 0, false,
                                      variantOverrides, &variantSelection, &variantError)) {
        return "{\"success\":false,\"errors\":[\"" + EscapeJsonString(variantError) + "\"]}";
    }
    if (!parser.BuildVariantReflection(originalPipelineRef, &variantSelection,
                                       &variantReflection, &variantError)) {
        return "{\"success\":false,\"errors\":[\"" + EscapeJsonString(variantError) + "\"]}";
    }
    if (dumpVariantSpace) {
        return SerializeVariantReflectionJson(variantReflection);
    }

    NodeRef specializedPipelineRef = parser.SpecializePipelineForVariants(originalPipelineRef,
                                                                         variantSelection,
                                                                         &variantError);
    if (specializedPipelineRef.IsNull()) {
        return "{\"success\":false,\"errors\":[\"" + EscapeJsonString(variantError) + "\"]}";
    }

    const PipelineData& pipeline = context.ast.GetPipeline(specializedPipelineRef);
    const char* sourceBase = lexer.GetSourceBase();
    RenderConfig renderConfig = CreateSyntheticRenderConfig(context.ast,
                                                            pipeline,
                                                            parser.symbolTable,
                                                            sourceBase,
                                                            "Demo");
    std::vector<GLReservedName> glReservedNames;
    std::string glNameError;
    u32 glNamePosition = 0;
    if (!GLNames::CheckPipelineNames(context.ast, pipeline, parser.symbolTable,
                                     &glReservedNames, &glNameError, &glNamePosition)) {
        u32 line = 0, column = 0;
        AST::UnpackPosition(glNamePosition, line, column);
        return "{\"success\":false,\"errors\":[{\"line\":" + std::to_string(line) +
               ",\"column\":" + std::to_string(column) +
               ",\"message\":\"" + EscapeJsonString(glNameError) + "\"}]}";
    }
    const ComputeGraphData* graphData = nullptr;
    ComputeGraphCompileResult graphResult = CompileComputeGraph(context.ast,
                                                               pipeline,
                                                               renderConfig,
                                                               sourceBase);
    if (!graphResult.success) {
        return "{\"success\":false,\"errors\":[\"" + EscapeJsonString(graphResult.error) + "\"]}";
    }
    if (!pipeline.computeGraph.IsNull()) {
        graphData = &context.ast.GetComputeGraph(pipeline.computeGraph);
    }

    // Build result JSON
    std::ostringstream json;
    std::ostringstream filesJson;
    bool firstFile = true;
    std::string baseName = StemFromPath(sourceFileName);

    // The stages' own diagnostics (lowering warnings such as BWSL1302) join
    // the parser's at the end of the result.
    std::vector<u8> stageDiagnosticMemory(64 * 1024);
    BWSL_Arena stageDiagnosticArena;
    stageDiagnosticArena.Initialize(stageDiagnosticMemory.data(), stageDiagnosticMemory.size());
    stageDiagnosticArena.EnableGrowth(stageDiagnosticMemory.size());
    DiagnosticStream stageDiagnostics;
    stageDiagnostics.Init(&stageDiagnosticArena);

    json << "{\"success\":true,\"shaders\":{";

    bool firstPass = true;
    for (u32 passIdx = 0; passIdx < pipeline.passes.count; passIdx++) {
        const PassData& pass = context.ast.GetPass(pipeline.passes[passIdx]);

        std::string passFallbackName = "pass" + std::to_string(passIdx);
        std::string passName = ResolveOutputName(pass.name, sourceBase, passFallbackName);
        std::string outputStem = BuildPassOutputStem(baseName, passName, passFallbackName, pipeline.passes.count);

        bool isComputePass = !pass.computeShader.IsNull();

        // Create varying context for vertex->fragment data flow
        PassVaryingContext passVaryings;
        passVaryings.reservedGLNames = &glReservedNames;

        ShaderOutput vertResult;
        ShaderOutput fragResult;
        ShaderOutput compResult;

        if (isComputePass) {
            compResult = CompileShaderStage(
                context, parser, pass, ShaderStage::Compute,
                renderConfig, specializedPipelineRef, nullptr, sourceBase, emitInternals,
                &stageDiagnostics
            );
            if (!compResult.success) {
                return "{\"success\":false,\"errors\":[\"Compute shader: " + EscapeJsonString(compResult.error) + "\"]}";
            }
        } else {
            // Compile vertex shader
            vertResult = CompileShaderStage(
                context, parser, pass, ShaderStage::Vertex,
                renderConfig, specializedPipelineRef, &passVaryings, sourceBase, emitInternals,
                &stageDiagnostics
            );

            if (!vertResult.success) {
                return "{\"success\":false,\"errors\":[\"Vertex shader: " + EscapeJsonString(vertResult.error) + "\"]}";
            }

            // Compile fragment shader
            fragResult = CompileShaderStage(
                context, parser, pass, ShaderStage::Fragment,
                renderConfig, specializedPipelineRef, &passVaryings, sourceBase, emitInternals,
                &stageDiagnostics
            );

            if (!fragResult.success) {
                return "{\"success\":false,\"errors\":[\"Fragment shader: " + EscapeJsonString(fragResult.error) + "\"]}";
            }
        }

        std::vector<ExplicitSamplerUse> reflectionSamplerUses;
        if (!vertResult.explicitSamplerUses.empty()) {
            reflectionSamplerUses.insert(reflectionSamplerUses.end(),
                                         vertResult.explicitSamplerUses.begin(),
                                         vertResult.explicitSamplerUses.end());
        }
        if (!fragResult.explicitSamplerUses.empty()) {
            reflectionSamplerUses.insert(reflectionSamplerUses.end(),
                                         fragResult.explicitSamplerUses.begin(),
                                         fragResult.explicitSamplerUses.end());
        }
        if (!compResult.explicitSamplerUses.empty()) {
            reflectionSamplerUses.insert(reflectionSamplerUses.end(),
                                         compResult.explicitSamplerUses.begin(),
                                         compResult.explicitSamplerUses.end());
        }

        ResourceReflectionConfig reflectionConfig;
        reflectionConfig.vertexPullingMode = ResourceReflectionConfig::VertexPullingMode::Disabled;
        reflectionConfig.descriptorSet = 0;

        const std::vector<ReflectedResourceBinding> reflectedResources =
            BuildResolvedResourceReflection(&context.ast,
                                           &pipeline,
                                           &pass,
                                           parser.symbolTable,
                                           sourceBase,
                                           isComputePass ? nullptr : &vertResult.analysis,
                                           isComputePass ? nullptr : &fragResult.analysis,
                                           isComputePass ? &compResult.analysis : nullptr,
                                           reflectionConfig,
                                           reflectionSamplerUses.empty() ? nullptr : &reflectionSamplerUses);

        // Add to JSON
        if (!firstPass) json << ",";
        firstPass = false;

        json << "\"" << passName << "\":{";
        if (isComputePass) {
            const ShaderStageData& computeStage = context.ast.GetShaderStage(pass.computeShader);
            const std::string computeFileName = BuildStageOutputFileName(outputStem, ShaderStage::Compute);
            json << "\"compute\":\"" << EscapeJsonString(compResult.computeGlsl) << "\",";
            json << "\"workgroupSize\":[" << computeStage.workgroupSizeX << ","
                 << computeStage.workgroupSizeY << "," << computeStage.workgroupSizeZ << "],";
            AppendResourceReflectionJson(json, reflectedResources);
            json << ",\"webgl\":{";
            AppendWebGLStageJson(json, ShaderStage::Compute, &context.ast, &pipeline, nullptr, sourceBase, reflectedResources);
            json << "},";
            json << "\"files\":{\"compute\":\"" << EscapeJsonString(computeFileName) << "\",";
            json << "\"computeJson\":\"" << EscapeJsonString(computeFileName + ".json") << "\"";
            if (emitSpirv) {
                json << ",\"computeSpv\":\"" << EscapeJsonString(computeFileName + ".spv") << "\"";
            }
            json << "}";

            AppendSourceFileJson(filesJson, firstFile, computeFileName, passName,
                                 ShaderStage::Compute, compResult.computeGlsl);
            AppendWebGLSidecarFileJson(filesJson, firstFile, computeFileName + ".json",
                                       passName, ShaderStage::Compute, &context.ast,
                                       &pipeline, nullptr, sourceBase, reflectedResources);
            if (emitSpirv) {
                AppendSpirvFileJson(filesJson, firstFile, computeFileName + ".spv",
                                    passName, ShaderStage::Compute, compResult.spirv);
            }
        } else {
            const std::string vertexFileName = BuildStageOutputFileName(outputStem, ShaderStage::Vertex);
            const std::string fragmentFileName = BuildStageOutputFileName(outputStem, ShaderStage::Fragment);
            json << "\"vertex\":\"" << EscapeJsonString(vertResult.vertexGlsl) << "\",";
            json << "\"fragment\":\"" << EscapeJsonString(fragResult.fragmentGlsl) << "\",";
            AppendResourceReflectionJson(json, reflectedResources);
            json << ",\"webgl\":{";
            AppendWebGLStageJson(json, ShaderStage::Vertex, &context.ast, &pipeline, &pass, sourceBase, reflectedResources);
            json << ",";
            AppendWebGLStageJson(json, ShaderStage::Fragment, &context.ast, &pipeline, nullptr, sourceBase, reflectedResources);
            json << "},";

            // Add varyings metadata (vertex output -> fragment input mappings)
            json << "\"varyings\":{";
            bool firstVarying = true;
            for (u32 i = 0; i < passVaryings.count; i++) {
                const auto& varying = passVaryings.varyings[i];
                if (varying.name[0] == '\0') continue;  // Skip if name wasn't stored
                if (!firstVarying) json << ",";
                json << "\"" << varying.name << "\":" << varying.slot;
                firstVarying = false;
            }
            json << "},";
            json << "\"files\":{\"vertex\":\"" << EscapeJsonString(vertexFileName) << "\",";
            json << "\"vertexJson\":\"" << EscapeJsonString(vertexFileName + ".json") << "\",";
            json << "\"fragment\":\"" << EscapeJsonString(fragmentFileName) << "\",";
            json << "\"fragmentJson\":\"" << EscapeJsonString(fragmentFileName + ".json") << "\"";
            if (emitSpirv) {
                json << ",\"vertexSpv\":\"" << EscapeJsonString(vertexFileName + ".spv") << "\",";
                json << "\"fragmentSpv\":\"" << EscapeJsonString(fragmentFileName + ".spv") << "\"";
            }
            json << "}";

            AppendSourceFileJson(filesJson, firstFile, vertexFileName, passName,
                                 ShaderStage::Vertex, vertResult.vertexGlsl);
            AppendWebGLSidecarFileJson(filesJson, firstFile, vertexFileName + ".json",
                                       passName, ShaderStage::Vertex, &context.ast,
                                       &pipeline, &pass, sourceBase, reflectedResources);
            if (emitSpirv) {
                AppendSpirvFileJson(filesJson, firstFile, vertexFileName + ".spv",
                                    passName, ShaderStage::Vertex, vertResult.spirv);
            }

            AppendSourceFileJson(filesJson, firstFile, fragmentFileName, passName,
                                 ShaderStage::Fragment, fragResult.fragmentGlsl);
            AppendWebGLSidecarFileJson(filesJson, firstFile, fragmentFileName + ".json",
                                       passName, ShaderStage::Fragment, &context.ast,
                                       &pipeline, nullptr, sourceBase, reflectedResources);
            if (emitSpirv) {
                AppendSpirvFileJson(filesJson, firstFile, fragmentFileName + ".spv",
                                    passName, ShaderStage::Fragment, fragResult.spirv);
            }
        }

        json << "}";
    }

    json << "},\"files\":[";
    json << filesJson.str();
    json << "],\"variants\":" << SerializeVariantReflectionJson(variantReflection);

    if (graphData) {
        json << ",\"computeGraph\":{";
        json << "\"executionOrder\":[";
        for (size_t i = 0; i < graphResult.graph.executionOrder.size(); i++) {
            if (i > 0) json << ",";
            json << "\"" << graphResult.graph.executionOrder[i].ToString(sourceBase) << "\"";
        }
        json << "],";

        json << "\"barriers\":[";
        for (size_t i = 0; i < graphResult.graph.barriers.size(); i++) {
            if (i > 0) json << ",";
            const auto& barrier = graphResult.graph.barriers[i];
            json << "{\"before\":\"" << barrier.beforeNode.ToString(sourceBase) << "\",";
            json << "\"after\":\"" << barrier.afterNode.ToString(sourceBase) << "\",";
            json << "\"type\":\"" << BarrierTypeToString(barrier.type) << "\",";
            json << "\"resource\":\"" << barrier.resourceName.ToString(sourceBase) << "\"}";
        }
        json << "],";

        json << "\"nodes\":{";
        for (u32 i = 0; i < graphData->nodes.count; i++) {
            if (i > 0) json << ",";
            const ComputeGraphNode& node = graphData->nodes[i];
            json << "\"" << node.passName.ToString(sourceBase) << "\":{";

            json << "\"inputs\":[";
            for (u32 in = 0; in < node.inputs.count; in++) {
                if (in > 0) json << ",";
                const auto& input = node.inputs[in];
                json << "{\"name\":\"" << input.name.ToString(sourceBase) << "\",";
                json << "\"access\":\"" << AccessModeToString(input.access) << "\"}";
            }
            json << "],";

            json << "\"outputs\":[";
            for (u32 out = 0; out < node.outputs.count; out++) {
                if (out > 0) json << ",";
                json << "\"" << node.outputs[out].ToString(sourceBase) << "\"";
            }
            json << "]";

            json << "}";
        }
        json << "}";
        json << "}";
    }

    // Add internals if requested (must iterate passes again to get the data)
    if (emitInternals) {
        // The stages' diagnostics are in the result already; drop the repeats.
        DiagnosticStream internalsDiagnostics;
        internalsDiagnostics.Init(&stageDiagnosticArena);
        json << ",\"internals\":[";
        bool firstInternal = true;
        for (u32 passIdx = 0; passIdx < pipeline.passes.count; passIdx++) {
            const PassData& pass = context.ast.GetPass(pipeline.passes[passIdx]);
            std::string passName = ResolveOutputName(
                pass.name, sourceBase, "pass" + std::to_string(passIdx));

            // Recompile with internals capture (we need the IR/SPIR-V dumps)
            PassVaryingContext passVaryings;
            bool isComputePass = !pass.computeShader.IsNull();

            if (isComputePass) {
                ShaderOutput compResult = CompileShaderStage(
                    context, parser, pass, ShaderStage::Compute,
                    renderConfig, specializedPipelineRef, nullptr, sourceBase, true, &internalsDiagnostics
                );
                if (compResult.success) {
                    if (!firstInternal) json << ",";
                    firstInternal = false;
                    json << "{\"pass\":\"" << passName << "\",\"stage\":\"compute\",";
                    json << "\"ir\":\"" << EscapeJsonString(compResult.irDump) << "\",";
                    json << "\"spirv_dis\":\"" << EscapeJsonString(compResult.spirvDis) << "\"}";
                }
            } else {
                ShaderOutput vertResult = CompileShaderStage(
                    context, parser, pass, ShaderStage::Vertex,
                    renderConfig, specializedPipelineRef, &passVaryings, sourceBase, true, &internalsDiagnostics
                );
                if (vertResult.success) {
                    if (!firstInternal) json << ",";
                    firstInternal = false;
                    json << "{\"pass\":\"" << passName << "\",\"stage\":\"vertex\",";
                    json << "\"ir\":\"" << EscapeJsonString(vertResult.irDump) << "\",";
                    json << "\"spirv_dis\":\"" << EscapeJsonString(vertResult.spirvDis) << "\"}";
                }

                ShaderOutput fragResult = CompileShaderStage(
                    context, parser, pass, ShaderStage::Fragment,
                    renderConfig, specializedPipelineRef, &passVaryings, sourceBase, true, &internalsDiagnostics
                );
                if (fragResult.success) {
                    if (!firstInternal) json << ",";
                    firstInternal = false;
                    json << "{\"pass\":\"" << passName << "\",\"stage\":\"fragment\",";
                    json << "\"ir\":\"" << EscapeJsonString(fragResult.irDump) << "\",";
                    json << "\"spirv_dis\":\"" << EscapeJsonString(fragResult.spirvDis) << "\"}";
                }
            }
        }
        json << "]";
    }

    std::string diagnostics = BuildNameDiagnosticsArrayJson(context.Diag(), source, sourceFileName);
    const std::string stageEntries =
        BuildNameDiagnosticsArrayJson(stageDiagnostics, source, sourceFileName, false, sourceFileName);
    if (stageEntries.size() > 2) {
        diagnostics.pop_back();
        diagnostics += (diagnostics.size() > 1 ? "," : "") + stageEntries.substr(1);
    }
    json << ",\"diagnostics\":" << diagnostics << "}";

    return json.str();
}

// ============= C API for Emscripten =============

// Global buffer for return value (Emscripten needs stable memory)
static std::string g_resultBuffer;

extern "C" {

// Main compile function - takes BWSL source, a reserved/ignored compatibility string,
// and optional flags.
// flags: "-internals" to include IR dump and SPIR-V disassembly in output
//        "-spv" to include generated SPIR-V sidecar files in output.files
//        "-source-file <path>" to set the output filename stem
//        "-modules <path>" to add module search path (can be used multiple times)
//        "-variant name=value" to specialize one named variant (can be used multiple times)
//        "-dump-variant-space" to return variant reflection JSON without shader output
//        "--optimizations <list>" to choose optimizations, as bwslc does
// Returns JSON string with compiled shaders and metadata
const char* compile(const char* bwslSource, const char* rcfgSource, const char* flags) {
    bool emitInternals = flags && strstr(flags, "-internals") != nullptr;
    bool emitSpirv = flags && strstr(flags, "-spv") != nullptr;
    bool dumpVariantSpace = flags && strstr(flags, "-dump-variant-space") != nullptr;

    std::string sourceFileName;
    std::vector<std::string> modulePaths;
    std::vector<VariantOverride> variantOverrides;
    g_optimizations = Optimizations::Default();
    if (flags) {
        // "--optimizations <list>", "-optimizations <list>" or "--optimizations=<list>"
        const char* option = strstr(flags, "-optimizations");
        if (option) {
            const char* p = option + strlen("-optimizations");
            if (*p == '=' || *p == ' ') p++;
            while (*p == ' ') p++;
            const char* end = p;
            while (*end && *end != ' ') end++;
            std::string error = "expects a group or optimization names";
            if (end == p || !Optimizations::Parse(std::string_view(p, end - p), &g_optimizations, &error)) {
                g_resultBuffer = "{\"success\":false,\"errors\":[\"--optimizations: " +
                                 EscapeJsonString(error) + "\"]}";
                return g_resultBuffer.c_str();
            }
        }

        const char* p = flags;
        while ((p = strstr(p, "-modules ")) != nullptr) {
            p += 9;  // Skip "-modules "
            while (*p == ' ') p++;  // Skip extra spaces
            const char* end = p;
            while (*end && *end != ' ' && *end != '\0') end++;
            if (end > p) {
                modulePaths.push_back(std::string(p, end - p));
            }
            p = end;
        }

        p = flags;
        while ((p = strstr(p, "-source-file ")) != nullptr) {
            p += 13;  // Skip "-source-file "
            while (*p == ' ') p++;
            const char* end = p;
            while (*end && *end != ' ' && *end != '\0') end++;
            if (end > p) {
                sourceFileName = std::string(p, end - p);
            }
            p = end;
        }

        p = flags;
        while ((p = strstr(p, "--source-file ")) != nullptr) {
            p += 14;  // Skip "--source-file "
            while (*p == ' ') p++;
            const char* end = p;
            while (*end && *end != ' ' && *end != '\0') end++;
            if (end > p) {
                sourceFileName = std::string(p, end - p);
            }
            p = end;
        }

        p = flags;
        while ((p = strstr(p, "-variant ")) != nullptr) {
            p += 9;  // Skip "-variant "
            while (*p == ' ') p++;
            const char* end = p;
            while (*end && *end != ' ' && *end != '\0') end++;
            if (end > p) {
                std::string assignment(p, end - p);
                size_t equals = assignment.find('=');
                if (equals != std::string::npos && equals > 0 && equals + 1 < assignment.size()) {
                    VariantOverride overrideValue;
                    overrideValue.name = assignment.substr(0, equals);
                    overrideValue.value = assignment.substr(equals + 1);
                    variantOverrides.push_back(std::move(overrideValue));
                }
            }
            p = end;
        }
    }

    g_resultBuffer = CompileToJson(bwslSource,
                                   rcfgSource ? rcfgSource : "",
                                   emitInternals,
                                   emitSpirv,
                                   sourceFileName,
                                   modulePaths,
                                   variantOverrides,
                                   dumpVariantSpace);
    return g_resultBuffer.c_str();
}

// Version info
const char* getVersion() {
    return "BWSL Compiler " VERSION " (WASM)";
}

// ============= Symbol Export for Autocomplete =============

static const char* SymbolKindToString(SymbolKind kind) {
    switch (kind) {
        case SymbolKind::VARIABLE: return "variable";
        case SymbolKind::FUNCTION: return "function";
        case SymbolKind::ATTRIBUTE: return "attribute";
        case SymbolKind::RESOURCE: return "resource";
        case SymbolKind::SHADER_STAGE: return "stage";
        case SymbolKind::PASS: return "pass";
        case SymbolKind::RENDER_TARGET: return "renderTarget";
        case SymbolKind::BUFFER_GROUP: return "bufferGroup";
        case SymbolKind::UNIFORM_BUFFER: return "uniform";
        case SymbolKind::EVAL_CONSTANT: return "constant";
        case SymbolKind::EVAL_FUNCTION: return "evalFunction";
        case SymbolKind::ENUM_SYMBOL: return "enumValue";
        case SymbolKind::ENUM: return "enum";
        case SymbolKind::CONSTRAINT: return "constraint";
        case SymbolKind::GENERIC_FUNCTION: return "genericFunction";
        case SymbolKind::CUSTOM_TYPE: return "struct";
        default: return "unknown";
    }
}

static std::string GetSymbolsJson(const char* bwslSource, const char* rcfgSource, const std::vector<std::string>& modulePaths = {}) {
    (void)rcfgSource;
    std::string source(bwslSource);
    std::ostringstream json;

    // Set up module search paths from flags
    BWSL::ClearModuleSearchPaths();
    for (const auto& path : modulePaths) {
        BWSL::AddModuleSearchPath(path);
    }

    // Parse BWSL source
    CompilationContext context;
    TokenStream stream;
    stream.Init(&context.arena, source.c_str(), source.length());
    Lexer lexer(source, stream);
    lexer.Tokenize();
    Parser parser;
    parser.Init(&lexer, &stream, &context);

    // Try to parse - continue even if there are errors
    parser.ParseDocument();

    const char* sourceBase = lexer.GetSourceBase();
    const SymbolTableData& symTable = parser.symbolTable;

    json << "{\"symbols\":[";

    bool first = true;

    // Export symbols from the symbol table
    for (u32 i = 0; i < symTable.symbols.count; i++) {
        const Symbol& sym = symTable.symbols[i];

        // Skip internal/hash-only symbols that have no readable name
        std::string name;
        if (!sym.name.isHashOnly() && sourceBase) {
            name = std::string(sym.name.view(sourceBase));
        } else {
            // Try reverse lookup for hash-only names
            std::string reversed = ReverseLookup::GetString(sym.name.nameHash);
            if (!reversed.empty()) {
                name = reversed;
            } else {
                continue;  // Skip unnamed symbols
            }
        }

        // Skip symbols with 'resources.' prefix for cleaner autocomplete
        if (name.find("resources.") == 0) {
            name = name.substr(10);  // Remove prefix for display
        }

        if (!first) json << ",";
        first = false;

        json << "{\"name\":\"" << EscapeJsonString(name) << "\"";
        json << ",\"kind\":\"" << SymbolKindToString(sym.kind) << "\"";
        json << ",\"scope\":" << sym.scopeLevel;

        // Add type info for variables
        if (sym.kind == SymbolKind::VARIABLE && sym.index < symTable.variables.count) {
            const VariableData& var = symTable.variables[sym.index];
            json << ",\"type\":\"" << CoreTypeToString(var.typeInfo.coreType) << "\"";
            if (var.isConst) json << ",\"const\":true";
        }

        // Add type info for attributes
        if (sym.kind == SymbolKind::ATTRIBUTE && sym.index < symTable.attributes.count) {
            const AttributeData& attr = symTable.attributes[sym.index];
            json << ",\"type\":\"" << CoreTypeToString(attr.typeInfo.coreType) << "\"";
        }

        // Add type info for resources (uniforms)
        if (sym.kind == SymbolKind::RESOURCE && sym.index < symTable.resources.count) {
            const ResourceData& res = symTable.resources[sym.index];
            CoreType coreType = static_cast<CoreType>(res.coreType);
            if (coreType != CoreType::INVALID && coreType != CoreType::CUSTOM) {
                json << ",\"type\":\"" << CoreTypeToString(coreType) << "\"";
            }
        }

        // Add return type for functions
        if (sym.kind == SymbolKind::FUNCTION && sym.index < symTable.functions.count) {
            const FunctionData& func = symTable.functions[sym.index];
            json << ",\"returnType\":\"" << CoreTypeToString(func.returnType) << "\"";
        }

        json << "}";
    }

    json << "],";

    // Add built-in types
    json << "\"types\":[";
    json << "\"float\",\"float2\",\"float3\",\"float4\",";
    json << "\"int\",\"int2\",\"int3\",\"int4\",";
    json << "\"uint\",\"uint2\",\"uint3\",\"uint4\",";
    json << "\"bool\",\"mat2\",\"mat3\",\"mat4\"";
    json << "],";

    // Add keywords
    json << "\"keywords\":[";
    json << "\"pipeline\",\"pass\",\"vertex\",\"fragment\",\"compute\",";
    json << "\"attributes\",\"use\",\"using\",\"resources\",";
    json << "\"output\",\"input\",\"if\",\"else\",\"for\",\"while\",\"return\",";
    json << "\"const\",\"eval\",\"struct\",\"enum\"";
    json << "]}";

    return json.str();
}

// Get symbols for autocomplete.
// Returns JSON with symbols, types, and keywords
// flags: "-modules <path>" to add module search path (can be used multiple times)
const char* getSymbols(const char* bwslSource, const char* rcfgSource, const char* flags) {
    // Parse -modules flags
    std::vector<std::string> modulePaths;
    if (flags) {
        const char* p = flags;
        while ((p = strstr(p, "-modules ")) != nullptr) {
            p += 9;  // Skip "-modules "
            while (*p == ' ') p++;  // Skip extra spaces
            const char* end = p;
            while (*end && *end != ' ' && *end != '\0') end++;
            if (end > p) {
                modulePaths.push_back(std::string(p, end - p));
            }
            p = end;
        }
    }

    g_resultBuffer = GetSymbolsJson(bwslSource, rcfgSource ? rcfgSource : "", modulePaths);
    return g_resultBuffer.c_str();
}

} // extern "C"

// Entry point for testing (not used in WASM)
#ifndef BWSL_WASM
int main(int argc, char* argv[]) {
    if (argc < 2) {
        printf("Usage: %s <bwsl-source>\n", argv[0]);
        return 1;
    }

    const char* result = compile(argv[1], "", "");
    printf("%s\n", result);
    return 0;
}
#endif
