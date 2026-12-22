#pragma once

// CORTAO screen-space ambient occlusion (https://github.com/theagentd/CORTAO, MIT) for OpenRenderGraph hosts: a prepass, the
// main pass and a filter pass, which read the host's linear depth and normals and write a world-space bent normal and the
// visibility (org::cortao::res::OutputAO).

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include <DirectXMath.h>

namespace org { class RenderGraph; }
namespace org { struct IHostExecutionData; }
namespace org::modules { class IModuleHost; }

namespace org::cortao {

// The prefix the module's shaders are named and included under: its shader root.
inline constexpr std::string_view kShaderPrefix = "CortaoShaders/";

// The resources AddPasses registers, all at the render size:
// - PackedData, R32_UInt with mips: linear depth with a packed normal in its low bits (mips 0 to 7 at most).
// - WorkingAO, R32_UInt: the main pass's visibility and view-space bent normal as snorm8x4, gathered by the filter.
// - OutputAO, R8G8B8A8_SNorm: the filtered world-space bent normal (rgb) and visibility (a). A zero normal means the blur
//   cancelled it out: readers fall back to their shading normal.
namespace res {
inline constexpr std::string_view PackedData = "Cortao::PackedData";
inline constexpr std::string_view WorkingAO = "Cortao::WorkingAO";
inline constexpr std::string_view OutputAO = "Cortao::OutputAO";
} // namespace res

inline constexpr std::string_view kPrepassName = "CORTAOPrepass";
inline constexpr std::string_view kMainPassName = "CORTAOMainPass";
inline constexpr std::string_view kFilterPassName = "CORTAOFilterPass";

// CORTAO's quality presets, Minimal to Ultra: the main pass's samples per pixel.
inline constexpr std::array<uint32_t, 7> kSampleCounts = { 4u, 6u, 8u, 12u, 16u, 24u, 32u };
inline constexpr uint32_t kDefaultSampleCount = 8u;

// The preset closest to a requested sample count.
inline uint32_t ClampSampleCount(uint32_t requested) {
    uint32_t best = kSampleCounts.front();
    for (const uint32_t count : kSampleCounts) {
        const uint32_t distance = count > requested ? count - requested : requested - count;
        const uint32_t bestDistance = best > requested ? best - requested : requested - best;
        if (distance < bestDistance) best = count;
    }
    return best;
}

// The tuning read every frame. Out-of-range values are clamped.
struct Parameters {
    float radius = 1.0f; // World units: occluders are found within it.
    float screenRadiusRatio = 0.2f; // The largest screen-space radius, as a fraction of the screen height.
    float mipBias = -4.0f;
    float slopeCompensation = 4.0f;
    float backfaceThreshold = 0.5f;
    float backfaceBoost = 0.0f;
    float filterDepthSensitivity = 512.0f;
    float filterNormalSensitivity = 128.0f;
};

// The primary view of a frame. Matrices are row-vector (DirectXMath) and right-handed, looking down -Z.
struct Frame {
    DirectX::XMFLOAT4X4 view{};
    DirectX::XMFLOAT4X4 viewInverse{};
    DirectX::XMFLOAT4X4 jitteredProjection{}; // Its off-centre (jitter) terms in [2][0] and [2][1].
    DirectX::XMFLOAT4X4 projectionInverse{};
    float zNear = 0.1f;
    DirectX::XMUINT2 renderSize{ 1u, 1u }; // Must be Options::renderSize.
    uint64_t frameNumber = 0;
    // Whether an upscaler accumulates frames. CORTAO has no temporal filter of its own: the noise moves every frame only while
    // one does, and without one the filter takes its larger kernel.
    bool temporalAccumulation = false;
};

struct Options {
    // Required. The host's module services: the passes declare their pipelines through its IModulePipelineService.
    org::modules::IModuleHost* host = nullptr;
    // The folder the host staged the module's shaders in (cortao_stage_module_shaders), which the module registers as its shader root (kShaderPrefix)
    // with the host's pipeline service. Empty: the host registered the root itself.
    std::filesystem::path shaderDirectory;
    // The size the resources are made at: a change of it needs a new graph. The passes skip a frame of another size, leaving the
    // output as it was, and log an error the first time.
    DirectX::XMUINT2 renderSize{ 1u, 1u };
    // Samples per pixel, one of kSampleCounts (others take the closest). Fixed for the graph: it is a pipeline define.
    uint32_t sampleCount = kDefaultSampleCount;
    // The host's resources the passes read, by name: the primary view's linear depth (R32 float, positive view depth, 3e38 or
    // more where nothing was drawn; mip 0 is read) and its world-space normals (xyz of a float4 texture).
    std::string linearDepth;
    std::string normals;
    // Required. The frame a pass's host data (an update or preparation context's) is for; none skips the frame.
    std::function<std::optional<Frame>(const org::IHostExecutionData*)> frame;
    // The tuning, read once a frame. No function keeps the defaults.
    std::function<Parameters()> parameters;
};

// Registers the resources and builds the three passes into the graph, in order (prepass, main, filter). Throws
// std::invalid_argument when the host offers no pipeline service, or no frame function or input name is given.
void AddPasses(org::RenderGraph& graph, const Options& options);

} // namespace org::cortao
