#include <ORGCORTAO/Cortao.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <ORGModuleServices/Modules/ModuleHost.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <ORGModuleServices/Modules/ModuleRootAbi.h>
#include <ORGModuleServices/Modules/RecordHelpers.h>

#include "CORTAOParameters.h"
#include "CortaoFrameCheck.h"
#include "CortaoLookupTables.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Render/PassBuilders.h"
#include "Render/RenderGraph/RenderGraph.h"
#include "Render/Runtime/IDescriptorService.h"
#include "Render/Runtime/UploadTypes.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"

namespace org::cortao {
namespace {

using enum org::modules::abi::MiscUintRootConstant;

// The constants buffer: CORTAO's three parameter structs back to back, then the view's rotation both ways. Mirrored by
// CORTAOConstants in shaders/cortaoCommon.hlsli, whose descriptor every pass gets in UintRootConstant10.
struct Constants {
    CORTAO::CORTAOPrepassParameters prepass;
    CORTAO::CORTAOMainPassParameters mainPass;
    CORTAO::CORTAOFilterPassParameters filter;
    uint32_t padding = 0;
    DirectX::XMFLOAT4X4 view;
    DirectX::XMFLOAT4X4 viewInverse;
};
static_assert(offsetof(Constants, mainPass) == 32, "cortaoCommon.hlsli expects the main pass parameters at 32 bytes.");
static_assert(offsetof(Constants, filter) == 112, "cortaoCommon.hlsli expects the filter parameters at 112 bytes.");
static_assert(offsetof(Constants, view) == 128, "cortaoCommon.hlsli expects the view matrix at 128 bytes.");
static_assert(sizeof(Constants) == 256, "cortaoCommon.hlsli expects 256 bytes of CORTAO constants.");

using detail::FrameFunction;

// The prepass writes at most 8 mips (CORTAO's limit); a small target has fewer.
uint32_t MipCount(DirectX::XMUINT2 resolution) {
    uint32_t largest = std::max(1u, std::max(resolution.x, resolution.y));
    uint32_t mips = 1;
    while (largest > 1u) { largest >>= 1u; ++mips; }
    return std::min(mips, 8u);
}

// The seed moves every frame only while an upscaler accumulates the noise.
uint32_t RandomSeed(const Frame& frame) {
    if (!frame.temporalAccumulation) return 0x2545F491u;
    uint32_t n = static_cast<uint32_t>(frame.frameNumber) * 0x9E3779B9u + 0x7F4A7C15u;
    n ^= n >> 16u; n *= 0x85EBCA6Bu; n ^= n >> 13u; n *= 0xC2B2AE35u; n ^= n >> 16u;
    return n;
}

DirectX::XMUINT2 FrameSize(const FrameFunction& frame, const org::IHostExecutionData* hostData) {
    const auto value = frame(hostData);
    return value ? value->renderSize : DirectX::XMUINT2{ 0u, 0u };
}

uint64_t PackSize(DirectX::XMUINT2 size) { return (uint64_t(size.x) << 32u) | size.y; }

uint32_t CreatePointSampler(org::runtime::IDescriptorService& descriptors) {
    rhi::SamplerDesc desc;
    desc.minFilter = rhi::Filter::Nearest;
    desc.magFilter = rhi::Filter::Nearest;
    desc.mipFilter = rhi::MipFilter::Nearest;
    desc.addressU = rhi::AddressMode::Border;
    desc.addressV = rhi::AddressMode::Border;
    desc.addressW = rhi::AddressMode::Border;
    desc.mipLodBias = 0.0f;
    desc.maxAnisotropy = 1;
    desc.compareEnable = false;
    desc.borderPreset = rhi::BorderPreset::TransparentBlack; // Off-screen packed data reads 0: no occluder.
    desc.minLod = 0.0f;
    desc.maxLod = 16.0f;
    return descriptors.CreateIndexedSampler(desc);
}

org::modules::ComputePipelineDesc Pipeline(const wchar_t* path, const wchar_t* entry, std::string name,
    std::vector<org::modules::PipelineShaderDefine> defines = {}) {
    org::modules::ComputePipelineDesc desc = org::modules::ComputePipeline(path, entry, std::move(name), std::move(defines));
    desc.shader.target = L"cs_6_7"; // Integer texture sampling and gathers.
    return desc;
}

std::shared_ptr<org::Buffer> CreateConstantBuffer() {
    constexpr uint32_t size = (sizeof(Constants) + 255u) & ~255u;
    auto buffer = org::Buffer::CreateShared(rhi::ContentLifetime::Persistent, rhi::HeapType::DeviceLocal, size, false);
    buffer->SetName("CORTAO constants");
    org::BufferBase::DescriptorRequirements views{};
    views.createCBV = true;
    views.cbvDesc = { .byteOffset = 0, .byteSize = size };
    buffer->SetDescriptorRequirements(views);
    buffer->RefreshDescriptorContents();
    return buffer;
}

std::shared_ptr<org::Buffer> CreateTableBuffer(size_t words, const char* name) {
    auto buffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
        rhi::ContentLifetime::Persistent, static_cast<uint32_t>(words), sizeof(uint32_t), false, false, false, rhi::HeapType::DeviceLocal);
    buffer->Materialize();
    buffer->SetName(name);
    return buffer;
}

std::shared_ptr<org::PixelBuffer> CreateTexture(DirectX::XMUINT2 size, rhi::Format format, bool mips, const char* name) {
    org::TextureDescription desc;
    desc.contentLifetime = rhi::ContentLifetime::Transient;
    desc.arraySize = 1;
    desc.channels = format == rhi::Format::R8G8B8A8_SNorm ? 4 : 1;
    desc.isCubemap = false;
    desc.hasUAV = true;
    desc.hasSRV = true;
    desc.format = format;
    desc.generateMipMaps = mips;
    desc.allowAlias = true;
    desc.imageDimensions.push_back(org::ImageDimensions{ size.x, size.y, 0, 0 });
    auto texture = org::PixelBuffer::CreateSharedUnmaterialized(desc);
    org::memory::SetResourceUsageHint(*texture, "CORTAO resources");
    texture->SetName(name);
    return texture;
}

// What every pass is made with.
struct Shared {
    org::modules::IModulePipelineService* pipelines = nullptr;
    std::shared_ptr<org::Buffer> constants;
    FrameFunction frame;
};

// ---------------------------------------------------------------------------------------------------------------------
// Prepass: linear depth and a packed normal, mips 0 to mipCount - 1. It also uploads the frame's constants for all three.

struct PrepassFrame {
    uint32_t groupsX = 0, groupsY = 0;
    bool operator==(const PrepassFrame&) const = default;
};
struct PrepassBindings {
    org::modules::ModulePipeline pipeline;
    org::DeclaredViewToken constants, depth, normals;
    std::array<org::DeclaredViewToken, 8> packedMips;
    uint32_t mipCount = 1;
};

class Prepass : public org::TypedRenderGraphPass<Prepass, PrepassFrame, PrepassBindings> {
public:
    Prepass(Shared shared, std::function<Parameters()> parameters, std::string linearDepth, std::string normals, uint32_t mipCount)
        : m_shared(std::move(shared)), m_parameters(std::move(parameters)), m_linearDepth(std::move(linearDepth)),
          m_normals(std::move(normals)), m_mipCount(mipCount) {}

    // Staged recordings: the values the revision names, taken without side effects (RenderGraphPass::TakeFrameValues).
    void TakeFrameValues(const org::UpdateExecutionContext& execution) override {
        m_renderSize = FrameSize(m_shared.frame, execution.hostData);
    }
    void Update(const org::UpdateExecutionContext& execution) override {
        const auto frame = m_shared.frame(execution.hostData);
        if (!frame) return;
        const Parameters parameters = m_parameters ? m_parameters() : Parameters{};

        CORTAO::CORTAOConfigurationParameters configuration{};
        configuration.width = frame->renderSize.x;
        configuration.height = frame->renderSize.y;
        configuration.mipCount = MipCount(frame->renderSize);
        configuration.randomSeed = RandomSeed(*frame);
        // D3D texture v runs down while NDC y runs up.
        configuration.flipY = true;
        configuration.isPerspective = true;
        // Row-vector matrices, as stored: the off-centre (jitter) terms are in [2][0] and [2][1], where CORTAO reads them.
        std::memcpy(configuration.projectionMatrix, frame->jitteredProjection.m, sizeof(configuration.projectionMatrix));
        std::memcpy(configuration.inverseProjectionMatrix, frame->projectionInverse.m, sizeof(configuration.inverseProjectionMatrix));
        configuration.nearPlane = frame->zNear;
        configuration.farPlane = std::numeric_limits<float>::infinity();
        configuration.maxRadius = std::max(1.0e-4f, parameters.radius);
        configuration.maxScreenspaceRadiusHeightRatio = std::clamp(parameters.screenRadiusRatio, 0.01f, 1.0f);
        configuration.mipBias = parameters.mipBias;
        configuration.maxSlopeCompensation = std::max(1.0f, parameters.slopeCompensation);
        configuration.backfaceThreshold = parameters.backfaceThreshold;
        configuration.backfaceBoost = std::clamp(parameters.backfaceBoost, 0.0f, 1.0f);
        configuration.filterDepthSensitivity = std::max(0.0f, parameters.filterDepthSensitivity);
        configuration.filterNormalSensitivity = std::max(0.0f, parameters.filterNormalSensitivity);

        Constants constants{};
        CORTAO::populatePrepassParameters(configuration, &constants.prepass);
        CORTAO::populateMainPassParameters(configuration, &constants.mainPass);
        CORTAO::populateFilterPassParameters(configuration, &constants.filter);
        // The prepass reads the linear depth map, so cortao_loadDepth hands it 1 / linear depth (0 for the sky) and the
        // prepass's linearization, 1 / (depth * scale + offset), is the identity.
        constants.prepass.depthScale = 1.0f;
        constants.prepass.depthOffset = 0.0f;
        constants.view = frame->view;
        constants.viewInverse = frame->viewInverse;

        UploadBufferData(&constants, sizeof(constants), org::runtime::UploadTarget::FromShared(m_shared.constants), 0);
    }

    PrepassBindings Declare(org::PassBuilder& builder) {
        builder.PreferQueue(org::QueueKind::Compute).AutomaticQueueAssignment();
        PrepassBindings bindings{};
        bindings.pipeline = m_shared.pipelines->DeclarePipeline(Pipeline(L"CortaoShaders/CORTAOPrepass.hlsl", L"CSCortaoPrepass", "CORTAO Prepass"));
        bindings.constants = builder.ConstantBuffer(m_shared.constants).View();
        bindings.depth = builder.ShaderResource(org::Subresources(org::ResourceIdentifier(m_linearDepth), org::Mip{ 0, 1 })).View();
        bindings.normals = builder.ShaderResource(m_normals).View();
        bindings.mipCount = m_mipCount;
        std::array<org::UavView, 8> views{};
        for (uint32_t mip = 0; mip < bindings.mipCount; ++mip) views[mip].mip = mip;
        auto packed = builder.UnorderedAccess(res::PackedData, std::span<const org::UavView>(views.data(), bindings.mipCount));
        for (uint32_t mip = 0; mip < bindings.mipCount; ++mip) bindings.packedMips[mip] = packed.View(mip);
        m_pipeline = bindings.pipeline;
        return bindings;
    }

    // Kept recordings: the dispatch follows the render size. The per-frame constants are uploaded by Update.
    void Revision(std::vector<uint64_t>& out) const {
        org::modules::AppendPipelineRevision(out, m_pipeline);
        out.push_back(PackSize(m_renderSize));
    }

    PrepassFrame Prepare(const PrepassBindings&, const org::PassPrepareContext& preparation) const {
        const auto size = FrameSize(m_shared.frame, preparation.preparationData);
        return { (size.x + 7u) / 8u, (size.y + 7u) / 8u };
    }

    static void Record(const PrepassBindings& bindings, const PrepassFrame& frame, org::PassRecordContext& context) {
        if (!frame.groupsX || !frame.groupsY) return;
        org::modules::record::MiscConstants constants{};
        constants[UintRootConstant0] = context.Index(bindings.depth);
        constants[UintRootConstant1] = context.Index(bindings.normals);
        // Mips past mipCount are never written (the prepass stops at mipCount); they repeat the last one.
        for (uint32_t mip = 0; mip < 8u; ++mip) {
            constants[UintRootConstant2 + mip] = context.Index(bindings.packedMips[std::min(mip, bindings.mipCount - 1u)]);
        }
        constants[UintRootConstant10] = context.Index(bindings.constants);
        org::modules::record::DispatchCompute(context, bindings.pipeline, constants, frame.groupsX, frame.groupsY);
    }

private:
    Shared m_shared;
    std::function<Parameters()> m_parameters;
    std::string m_linearDepth, m_normals;
    uint32_t m_mipCount = 1;
    org::modules::ModulePipeline m_pipeline;
    DirectX::XMUINT2 m_renderSize{};
};

// ---------------------------------------------------------------------------------------------------------------------
// Main pass: the occlusion rays, CORTAO_SAMPLE_COUNT samples per pixel (one pipeline per preset). Owns the lookup tables,
// uploaded once.

struct MainFrame {
    uint32_t groupsX = 0, groupsY = 0;
    bool operator==(const MainFrame&) const = default;
};
struct MainBindings {
    org::modules::ModulePipeline pipeline;
    uint32_t borderSampler = 0;
    org::DeclaredViewToken constants, packed, normals, occluderTable, bentNormalTable, output;
};

class MainPass : public org::TypedRenderGraphPass<MainPass, MainFrame, MainBindings> {
public:
    MainPass(Shared shared, std::string normals, uint32_t sampleCount)
        : m_shared(std::move(shared)), m_normals(std::move(normals)), m_sampleCount(sampleCount) {
        m_borderSampler = CreatePointSampler(DescriptorService());
        m_occluderTable = CreateTableBuffer(detail::OccluderLookupTableWords().size(), "CORTAO occluder lookup table");
        m_bentNormalTable = CreateTableBuffer(detail::BentNormalLookupTableWords().size(), "CORTAO bent normal lookup table");
    }

    void TakeFrameValues(const org::UpdateExecutionContext& execution) override {
        m_renderSize = FrameSize(m_shared.frame, execution.hostData);
    }
    void Update(const org::UpdateExecutionContext&) override {
        if (m_tablesUploaded) return;
        const auto occluderWords = detail::OccluderLookupTableWords();
        const auto bentNormalWords = detail::BentNormalLookupTableWords();
        UploadBufferData(occluderWords.data(), occluderWords.size_bytes(), org::runtime::UploadTarget::FromShared(m_occluderTable), 0);
        UploadBufferData(bentNormalWords.data(), bentNormalWords.size_bytes(), org::runtime::UploadTarget::FromShared(m_bentNormalTable), 0);
        m_tablesUploaded = true;
    }

    MainBindings Declare(org::PassBuilder& builder) {
        builder.PreferQueue(org::QueueKind::Compute).AutomaticQueueAssignment();
        MainBindings bindings{};
        bindings.pipeline = m_shared.pipelines->DeclarePipeline(Pipeline(L"CortaoShaders/CORTAOMain.hlsl", L"CSCortaoMain",
            "CORTAO Main (" + std::to_string(m_sampleCount) + " samples)",
            { { L"CORTAO_SAMPLE_COUNT", std::to_wstring(m_sampleCount) } }));
        bindings.borderSampler = m_borderSampler;
        bindings.constants = builder.ConstantBuffer(m_shared.constants).View();
        bindings.packed = builder.ShaderResource(res::PackedData).View();
        bindings.normals = builder.ShaderResource(m_normals).View();
        bindings.occluderTable = builder.ShaderResource(m_occluderTable).View();
        bindings.bentNormalTable = builder.ShaderResource(m_bentNormalTable).View();
        bindings.output = builder.UnorderedAccess(res::WorkingAO).View();
        m_pipeline = bindings.pipeline;
        return bindings;
    }
    void Revision(std::vector<uint64_t>& out) const {
        org::modules::AppendPipelineRevision(out, m_pipeline);
        out.push_back(PackSize(m_renderSize));
    }

    MainFrame Prepare(const MainBindings&, const org::PassPrepareContext& preparation) const {
        const auto size = FrameSize(m_shared.frame, preparation.preparationData);
        return { (size.x + 15u) / 16u, (size.y + 15u) / 16u };
    }

    static void Record(const MainBindings& bindings, const MainFrame& frame, org::PassRecordContext& context) {
        if (!frame.groupsX || !frame.groupsY) return;
        org::modules::record::MiscConstants constants{};
        constants[UintRootConstant0] = context.Index(bindings.packed);
        constants[UintRootConstant1] = context.Index(bindings.normals);
        constants[UintRootConstant2] = context.Index(bindings.occluderTable);
        constants[UintRootConstant3] = context.Index(bindings.bentNormalTable);
        constants[UintRootConstant4] = bindings.borderSampler;
        constants[UintRootConstant5] = context.Index(bindings.output);
        constants[UintRootConstant10] = context.Index(bindings.constants);
        org::modules::record::DispatchCompute(context, bindings.pipeline, constants, frame.groupsX, frame.groupsY);
    }

private:
    Shared m_shared;
    std::string m_normals;
    uint32_t m_sampleCount = kDefaultSampleCount;
    uint32_t m_borderSampler = 0;
    std::shared_ptr<org::Buffer> m_occluderTable;
    std::shared_ptr<org::Buffer> m_bentNormalTable;
    bool m_tablesUploaded = false;
    org::modules::ModulePipeline m_pipeline;
    DirectX::XMUINT2 m_renderSize{};
};

// ---------------------------------------------------------------------------------------------------------------------
// Filter pass: the sparse blur, 2x2 pixels per thread, into res::OutputAO. The large kernel runs when no upscaler
// accumulates the noise.

struct FilterFrame {
    bool largeKernel = false;
    uint32_t groupsX = 0, groupsY = 0;
    bool operator==(const FilterFrame&) const = default;
};
struct FilterBindings {
    org::modules::ModulePipeline smallPipeline, largePipeline;
    uint32_t borderSampler = 0;
    org::DeclaredViewToken constants, packed, working, output;
};

class FilterPass : public org::TypedRenderGraphPass<FilterPass, FilterFrame, FilterBindings> {
public:
    explicit FilterPass(Shared shared) : m_shared(std::move(shared)) {
        m_borderSampler = CreatePointSampler(DescriptorService());
    }

    FilterBindings Declare(org::PassBuilder& builder) {
        builder.PreferQueue(org::QueueKind::Compute).AutomaticQueueAssignment();
        FilterBindings bindings{};
        bindings.smallPipeline = m_shared.pipelines->DeclarePipeline(Pipeline(L"CortaoShaders/CORTAOFilter.hlsl", L"CSCortaoFilter",
            "CORTAO Filter", { { L"CORTAO_LARGE_FILTER", L"0" } }));
        bindings.largePipeline = m_shared.pipelines->DeclarePipeline(Pipeline(L"CortaoShaders/CORTAOFilter.hlsl", L"CSCortaoFilter",
            "CORTAO Filter (large)", { { L"CORTAO_LARGE_FILTER", L"1" } }));
        bindings.borderSampler = m_borderSampler;
        bindings.constants = builder.ConstantBuffer(m_shared.constants).View();
        bindings.packed = builder.ShaderResource(res::PackedData).View();
        bindings.working = builder.ShaderResource(res::WorkingAO).View();
        bindings.output = builder.UnorderedAccess(res::OutputAO).View();
        m_smallPipeline = bindings.smallPipeline;
        m_largePipeline = bindings.largePipeline;
        return bindings;
    }

    // The size and the kernel (whether an upscaler accumulates), taken each run. Without a frame the last kernel stays.
    void TakeFrameValues(const org::UpdateExecutionContext& execution) override {
        const auto frame = m_shared.frame(execution.hostData);
        m_renderSize = frame ? frame->renderSize : DirectX::XMUINT2{ 0u, 0u };
        if (frame) m_largeKernel = !frame->temporalAccumulation;
    }
    void Revision(std::vector<uint64_t>& out) const {
        org::modules::AppendPipelineRevision(out, m_smallPipeline);
        org::modules::AppendPipelineRevision(out, m_largePipeline);
        out.push_back(PackSize(m_renderSize));
        out.push_back(m_largeKernel ? 1u : 0u);
    }

    FilterFrame Prepare(const FilterBindings&, const org::PassPrepareContext& preparation) const {
        const auto size = FrameSize(m_shared.frame, preparation.preparationData);
        // Thread t writes the 2x2 block ending at pixel 2t + 1, so size / 2 + 1 threads cover a dimension.
        FilterFrame frame{};
        frame.largeKernel = m_largeKernel;
        if (!size.x || !size.y) return frame;
        frame.groupsX = (size.x / 2u + 1u + 7u) / 8u;
        frame.groupsY = (size.y / 2u + 1u + 7u) / 8u;
        return frame;
    }

    static void Record(const FilterBindings& bindings, const FilterFrame& frame, org::PassRecordContext& context) {
        if (!frame.groupsX || !frame.groupsY) return;
        org::modules::record::MiscConstants constants{};
        constants[UintRootConstant0] = context.Index(bindings.packed);
        constants[UintRootConstant1] = context.Index(bindings.working);
        constants[UintRootConstant2] = bindings.borderSampler;
        constants[UintRootConstant3] = context.Index(bindings.output);
        constants[UintRootConstant10] = context.Index(bindings.constants);
        org::modules::record::DispatchCompute(context, frame.largeKernel ? bindings.largePipeline : bindings.smallPipeline, constants,
            frame.groupsX, frame.groupsY);
    }

private:
    Shared m_shared;
    uint32_t m_borderSampler = 0;
    org::modules::ModulePipeline m_smallPipeline, m_largePipeline;
    DirectX::XMUINT2 m_renderSize{};
    bool m_largeKernel = false;
};

} // namespace

void AddPasses(org::RenderGraph& graph, const Options& options) {
    Shared shared;
    shared.pipelines = options.host ? options.host->GetService<org::modules::IModulePipelineService>() : nullptr;
    if (!shared.pipelines) throw std::invalid_argument("cortao::AddPasses needs a module host with an IModulePipelineService");
    org::modules::RegisterModuleShaderRoot(*shared.pipelines, kShaderPrefix, options.shaderDirectory, { "cortao::" });
    if (!options.frame) throw std::invalid_argument("cortao::AddPasses needs a frame function");
    if (options.linearDepth.empty() || options.normals.empty()) {
        throw std::invalid_argument("cortao::AddPasses needs the names of the host's linear depth and normals");
    }
    shared.frame = detail::FramesOfSize(options.frame, options.renderSize);
    shared.constants = CreateConstantBuffer();

    graph.RegisterResource(res::PackedData, CreateTexture(options.renderSize, rhi::Format::R32_UInt, true, "CORTAO Packed Data"));
    graph.RegisterResource(res::WorkingAO, CreateTexture(options.renderSize, rhi::Format::R32_UInt, false, "CORTAO Working AO"));
    graph.RegisterResource(res::OutputAO, CreateTexture(options.renderSize, rhi::Format::R8G8B8A8_SNorm, false, "CORTAO Output AO"));

    graph.BuildPass<Prepass>(std::string(kPrepassName), shared, options.parameters, options.linearDepth, options.normals,
        MipCount(options.renderSize));
    graph.BuildPass<MainPass>(std::string(kMainPassName), shared, options.normals, ClampSampleCount(options.sampleCount));
    graph.BuildPass<FilterPass>(std::string(kFilterPassName), shared);
}

} // namespace org::cortao
