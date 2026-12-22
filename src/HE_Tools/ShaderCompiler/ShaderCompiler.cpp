#include "ShaderCompiler.h"
#include <cstdint>

#include <glslang/Public/ShaderLang.h>
#include <glslang/Public/ResourceLimits.h>
#include <SPIRV/GlslangToSpv.h>

#include <spirv_msl.hpp>
#include <spirv_hlsl.hpp>
#include <spirv_glsl.hpp>

#include <mutex>
#include <Diagnostics/Log.h>

namespace he::shaderc
{
namespace
{
// glslang's process init/teardown is global, not re-entrant — serialise it.
std::mutex g_glslangMutex;

// glslang initialised ONCE per process, torn down at exit (TLS-201). Every compile
// used to pair InitializeProcess with FinalizeProcess, and the finalize throws away
// the built-in symbol tables the next parse then rebuilds from scratch: that rebuild
// was most of a small compile (~165 ms of it on an M-series Mac, Release). glslang
// counts its clients (ShInitialize/ShFinalize), so code that brackets its own use
// with Initialize/Finalize (two tests do) only moves the count and never tears the
// tables down under us. Caller holds g_glslangMutex, which still serialises the
// TShader/TProgram use itself.
void ensureGlslangProcess()
{
    struct Process
    {
        Process()  { glslang::InitializeProcess(); }
        ~Process() { glslang::FinalizeProcess(); }
    };
    static Process process;
}

EShLanguage toEsh(Stage s)
{
    switch (s)
    {
        case Stage::Vertex:   return EShLangVertex;
        case Stage::Fragment: return EShLangFragment;
        case Stage::Compute:  return EShLangCompute;
        case Stage::TessControl: return EShLangTessControl;
        case Stage::TessEval:    return EShLangTessEvaluation;
    }
    return EShLangFragment;
}

spv::ExecutionModel toExecutionModel(Stage s)
{
    switch (s)
    {
        case Stage::Vertex:      return spv::ExecutionModelVertex;
        case Stage::Fragment:    return spv::ExecutionModelFragment;
        case Stage::Compute:     return spv::ExecutionModelGLCompute;
        case Stage::TessControl: return spv::ExecutionModelTessellationControl;
        case Stage::TessEval:    return spv::ExecutionModelTessellationEvaluation;
    }
    return spv::ExecutionModelFragment;
}

bool isTessStage(Stage s) { return s == Stage::TessControl || s == Stage::TessEval; }

// SPIRV-Cross throws for HLSL tessellation stages; say what to do instead.
constexpr const char* kNoHlslTess =
    "he::shaderc: SPIRV-Cross emits no HLSL for tessellation stages; D3D hull/domain "
    "shaders are hand-written shells around a compileHlslKernel kernel\n";

// GLSL → SPIR-V. Caller holds g_glslangMutex.
bool glslToSpirv(const std::string& glsl, Stage stage,
                 std::vector<uint32_t>& spirvOut, std::string& log)
{
    const EShLanguage esh = toEsh(stage);
    glslang::TShader shader(esh);
    const char* src = glsl.c_str();
    shader.setStrings(&src, 1);
    shader.setEnvInput(glslang::EShSourceGlsl, esh, glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_2);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_5);

    const TBuiltInResource* res = GetDefaultResources();
    const EShMessages msgs = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);

    if (!shader.parse(res, 100, false, msgs))
    {
        log += "glslang parse: ";
        log += shader.getInfoLog();
        log += '\n';
        return false;
    }

    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(msgs))
    {
        log += "glslang link: ";
        log += program.getInfoLog();
        log += '\n';
        return false;
    }

    spv::SpvBuildLogger spvLog;
    glslang::SpvOptions spvOpts;
    glslang::GlslangToSpv(*program.getIntermediate(esh), spirvOut, &spvLog, &spvOpts);
    const std::string m = spvLog.getAllMessages();
    if (!m.empty()) log += m;
    return !spirvOut.empty();
}

// Desktop GLSL 4.30 (Target::Glsl430 / compileGlslPinned). From 4.20 on
// SPIRV-Cross writes `layout(binding = N)` on every resource that carries a
// Binding decoration, i.e. the canonical numbers (up to 33). The GL backend
// binds uniform blocks and samplers BY NAME (glUniformBlockBinding /
// glUniform1i, the GLSL 4.10 model), so their bindings are dropped here — a
// program then links the same way whether a stage is 4.10 or 4.30, and no
// canonical number can trip a driver limit. Storage buffers have no by-name
// route before a successful compile, so they keep a binding: the pinned one,
// else the canonical one (GL 4.3 only guarantees 8 SSBO bindings — pin
// anything above 7). A pin applies to any resource kind it matches.
std::string emitGlsl430(const std::vector<uint32_t>& spirv, const std::vector<GlslPin>& pins,
                        Stage stage)
{
    spirv_cross::CompilerGLSL c(spirv);
    spirv_cross::CompilerGLSL::Options o;
    o.version = 430u;
    o.es      = false;
    c.set_common_options(o);
    const spirv_cross::ShaderResources res = c.get_shader_resources();
    auto apply = [&](const spirv_cross::SmallVector<spirv_cross::Resource>& list, bool keepUnpinned) {
        for (const spirv_cross::Resource& r : list)
        {
            const uint32_t set     = c.get_decoration(r.id, spv::DecorationDescriptorSet);
            const uint32_t binding = c.get_decoration(r.id, spv::DecorationBinding);
            const GlslPin* pin = nullptr;
            for (const GlslPin& p : pins)
                if (p.stage == stage && p.set == set && p.binding == binding) { pin = &p; break; }
            if (pin)
                c.set_decoration(r.id, spv::DecorationBinding, pin->glBinding);
            else if (!keepUnpinned)
                c.unset_decoration(r.id, spv::DecorationBinding);
        }
    };
    apply(res.uniform_buffers,   /*keepUnpinned=*/false);
    apply(res.sampled_images,    /*keepUnpinned=*/false);
    apply(res.separate_images,   /*keepUnpinned=*/false);
    apply(res.separate_samplers, /*keepUnpinned=*/false);
    apply(res.storage_buffers,   /*keepUnpinned=*/true);
    apply(res.storage_images,    /*keepUnpinned=*/true);
    return c.compile();
}

// SPIR-V → textual target via SPIRV-Cross.
bool spirvToSource(const std::vector<uint32_t>& spirv, Target target,
                   std::string& out, std::string& log)
{
    try
    {
        switch (target)
        {
            case Target::Glsl430:
                // No pins: only the stage-matched pin lookup needs the stage,
                // and an empty list never consults it.
                out = emitGlsl430(spirv, {}, Stage::Fragment);
                return true;
            case Target::Msl:
            {
                spirv_cross::CompilerMSL c(spirv);
                spirv_cross::CompilerMSL::Options o;
                o.platform = spirv_cross::CompilerMSL::Options::macOS;
                o.set_msl_version(2, 3);
                c.set_msl_options(o);
                out = c.compile();
                return true;
            }
            case Target::HlslSm50:
            {
                spirv_cross::CompilerHLSL c(spirv);
                spirv_cross::CompilerHLSL::Options o;
                o.shader_model = 50;
                c.set_hlsl_options(o);
                out = c.compile();
                return true;
            }
            case Target::Glsl410:
            case Target::GlslEs300:
            {
                spirv_cross::CompilerGLSL c(spirv);
                spirv_cross::CompilerGLSL::Options o;
                o.version = (target == Target::Glsl410) ? 410u : 300u;
                o.es      = (target == Target::GlslEs300);
                // macOS GL 4.1 core does not expose GL_ARB_shading_language_420pack, so
                // don't emit `layout(binding = N)` on UBOs/samplers — the host binds blocks
                // via glUniformBlockBinding by name instead. (Vertex attribute locations are
                // core GLSL 330+ and stay.)
                o.enable_420pack_extension = false;
                c.set_common_options(o);
                out = c.compile();
                return true;
            }
            case Target::SpirvBinary:
                return true; // no textual source; spirv already carried in Result
        }
    }
    catch (const std::exception& e)
    {
        log += "SPIRV-Cross: ";
        log += e.what();
        log += '\n';
        return false;
    }
    return false;
}

// A shader that fails to compile is a hard failure with a very specific cause,
// and the caller only ever gets a bool + a log string it may or may not print.
// Report it here so the reason always lands in the engine log.
void reportShaderResult(const char* what, bool ok, const std::string& log, size_t glslBytes)
{
    if (ok)
    {
        if (!log.empty())
            HE_LOG_DEBUG(Shader, "%s succeeded with diagnostics: %s", what, log.c_str());
        return;
    }
    HE_LOG_ERROR(Shader, "%s failed (%zu bytes of GLSL): %s", what, glslBytes,
                 log.empty() ? "no diagnostics from the compiler" : log.c_str());
}
} // namespace

Result compile(const std::string& glsl, Stage stage, Target target)
{
    Result r;
    if (target == Target::HlslSm50 && isTessStage(stage))
    {
        r.log = kNoHlslTess;
        reportShaderResult("Shader compile", false, r.log, glsl.size());
        return r;
    }
    std::lock_guard<std::mutex> lock(g_glslangMutex);
    ensureGlslangProcess();
    if (glslToSpirv(glsl, stage, r.spirv, r.log))
        r.ok = spirvToSource(r.spirv, target, r.source, r.log);
    reportShaderResult("Shader compile", r.ok, r.log, glsl.size());
    return r;
}

Result compileMslPinned(const std::string& glsl, Stage stage,
                        const std::vector<MslPin>& pins,
                        const MslOptions& opts)
{
    Result r;
    std::lock_guard<std::mutex> lock(g_glslangMutex);
    ensureGlslangProcess();
    if (glslToSpirv(glsl, stage, r.spirv, r.log))
    {
        try
        {
            spirv_cross::CompilerMSL c(r.spirv);
            spirv_cross::CompilerMSL::Options o;
            o.platform = spirv_cross::CompilerMSL::Options::macOS;
            o.set_msl_version(2, 3);
            // subpassInput → [[color(n)]] framebuffer fetch (tile memory on
            // Apple GPUs) instead of an input-attachment texture bind.
            o.use_framebuffer_fetch_subpasses = opts.framebufferFetchSubpasses;
            if (opts.bindlessArgBuffer >= 0)
            {
                o.argument_buffers      = true;
                o.argument_buffers_tier = spirv_cross::CompilerMSL::Options::ArgumentBuffersTier::Tier2;
            }
            c.set_msl_options(o);
            if (opts.bindlessArgBuffer >= 0)
            {
                c.add_discrete_descriptor_set(0);
                c.set_argument_buffer_device_address_space(1, true);
                spirv_cross::MSLResourceBinding b{};
                b.stage      = toExecutionModel(stage);
                b.desc_set   = 1;
                b.binding    = spirv_cross::kArgumentBufferBinding;
                b.msl_buffer = static_cast<uint32_t>(opts.bindlessArgBuffer);
                c.add_msl_resource_binding(b);
            }
            if (opts.pushConstantBuffer >= 0)
            {
                spirv_cross::MSLResourceBinding b{};
                b.stage      = toExecutionModel(stage);
                b.desc_set   = spirv_cross::kPushConstDescSet;
                b.binding    = spirv_cross::kPushConstBinding;
                b.msl_buffer = static_cast<uint32_t>(opts.pushConstantBuffer);
                c.add_msl_resource_binding(b);
            }
            for (const auto& [set, binding] : opts.constexprLinearSamplers)
            {
                spirv_cross::MSLConstexprSampler s;
                s.min_filter = spirv_cross::MSL_SAMPLER_FILTER_LINEAR;
                s.mag_filter = spirv_cross::MSL_SAMPLER_FILTER_LINEAR;
                c.remap_constexpr_sampler_by_binding(set, binding, s);
            }
            for (const auto& [set, binding] : opts.constexprMipLinearSamplers)
            {
                spirv_cross::MSLConstexprSampler s;
                s.min_filter = spirv_cross::MSL_SAMPLER_FILTER_LINEAR;
                s.mag_filter = spirv_cross::MSL_SAMPLER_FILTER_LINEAR;
                s.mip_filter = spirv_cross::MSL_SAMPLER_MIP_FILTER_LINEAR;
                c.remap_constexpr_sampler_by_binding(set, binding, s);
            }
            for (const MslPin& p : pins)
            {
                spirv_cross::MSLResourceBinding b{};
                b.stage = toExecutionModel(p.stage);
                b.desc_set    = p.set;
                b.binding     = p.binding;
                b.msl_buffer  = p.mslBuffer;
                b.msl_texture = p.mslBuffer;
                b.msl_sampler = p.mslBuffer;
                c.add_msl_resource_binding(b);
            }
            r.source = c.compile();
            r.ok = true;
        }
        catch (const std::exception& e)
        {
            r.log += "SPIRV-Cross(MSL pinned): ";
            r.log += e.what();
            r.log += '\n';
        }
    }
    reportShaderResult("Pinned-MSL shader compile", r.ok, r.log, glsl.size());
    return r;
}

namespace
{
// compileHlslPinned and compileHlslKernel: one path, the kernel only renames the entry.
Result compileHlslImpl(const std::string& glsl, Stage stage, const std::vector<HlslPin>& pins,
                       const std::string& kernelEntry)
{
    Result r;
    if (isTessStage(stage))
    {
        r.log = kNoHlslTess;
        reportShaderResult("Pinned-HLSL shader compile", false, r.log, glsl.size());
        return r;
    }
    std::lock_guard<std::mutex> lock(g_glslangMutex);
    ensureGlslangProcess();
    if (glslToSpirv(glsl, stage, r.spirv, r.log))
    {
        try
        {
            spirv_cross::CompilerHLSL c(r.spirv);
            spirv_cross::CompilerHLSL::Options o;
            o.shader_model = 50;
            if (!kernelEntry.empty())
            {
                c.rename_entry_point("main", kernelEntry, toExecutionModel(stage));
                o.use_entry_point_name = true;
            }
            c.set_hlsl_options(o);
            for (const HlslPin& p : pins)
            {
                spirv_cross::HLSLResourceBinding b{};
                b.stage = toExecutionModel(p.stage);
                b.desc_set = p.set;
                b.binding  = p.binding;
                // One binding can be several HLSL resources at once (a GLSL
                // sampler2D is an SRV *and* a sampler), so every kind gets the
                // index; only the ones the resource actually has are consumed.
                b.cbv.register_binding     = p.reg;
                b.srv.register_binding     = p.reg;
                b.sampler.register_binding = (p.sampler == kHlslPinSamplerAsReg) ? p.reg : p.sampler;
                b.uav.register_binding     = p.reg;
                c.add_hlsl_resource_binding(b);
            }
            r.source = c.compile();
            r.ok = true;
        }
        catch (const std::exception& e)
        {
            r.log += "SPIRV-Cross(HLSL pinned): ";
            r.log += e.what();
            r.log += '\n';
        }
    }
    reportShaderResult("Pinned-HLSL shader compile", r.ok, r.log, glsl.size());
    return r;
}
} // namespace

Result compileHlslPinned(const std::string& glsl, Stage stage,
                         const std::vector<HlslPin>& pins)
{
    return compileHlslImpl(glsl, stage, pins, {});
}

Result compileHlslKernel(const std::string& glsl, const std::string& entryName,
                         const std::vector<HlslPin>& pins)
{
    return compileHlslImpl(glsl, Stage::Vertex, pins, entryName);
}

Result compileGlslPinned(const std::string& glsl, Stage stage,
                         const std::vector<GlslPin>& pins)
{
    Result r;
    std::lock_guard<std::mutex> lock(g_glslangMutex);
    ensureGlslangProcess();
    if (glslToSpirv(glsl, stage, r.spirv, r.log))
    {
        try
        {
            r.source = emitGlsl430(r.spirv, pins, stage);
            r.ok = true;
        }
        catch (const std::exception& e)
        {
            r.log += "SPIRV-Cross(GLSL 430 pinned): ";
            r.log += e.what();
            r.log += '\n';
        }
    }
    reportShaderResult("Pinned-GLSL430 shader compile", r.ok, r.log, glsl.size());
    return r;
}

MultiResult compileMany(const std::string& glsl, Stage stage,
                        const std::vector<Target>& targets)
{
    MultiResult mr;
    std::lock_guard<std::mutex> lock(g_glslangMutex);
    ensureGlslangProcess();
    if (glslToSpirv(glsl, stage, mr.spirv, mr.log))
    {
        mr.ok = true;
        mr.perTarget.reserve(targets.size());
        for (Target t : targets)
        {
            Result r;
            r.spirv = mr.spirv;
            r.ok = spirvToSource(mr.spirv, t, r.source, r.log);
            mr.ok = mr.ok && r.ok;
            mr.log += r.log;
            mr.perTarget.push_back(std::move(r));
        }
    }
    reportShaderResult("Multi-target shader compile", mr.ok, mr.log, glsl.size());
    return mr;
}
} // namespace he::shaderc
