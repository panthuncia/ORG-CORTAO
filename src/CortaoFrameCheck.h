#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include <spdlog/spdlog.h>

#include <ORGCORTAO/Cortao.h>

namespace org::cortao::detail {

using FrameFunction = std::function<std::optional<Frame>(const org::IHostExecutionData*)>;

// The host's frame function for a graph whose resources were made at `size`. A frame of another size reads as none, so the
// passes skip it: they would otherwise read and write past the resources, or leave part of them stale, with no sign of it. The
// first such frame of the graph is logged as an error.
inline FrameFunction FramesOfSize(FrameFunction frame, DirectX::XMUINT2 size) {
    return [frame = std::move(frame), size, reported = std::make_shared<std::atomic<bool>>(false)](
               const org::IHostExecutionData* hostData) -> std::optional<Frame> {
        auto value = frame(hostData);
        if (!value || (value->renderSize.x == size.x && value->renderSize.y == size.y)) return value;
        if (!reported->exchange(true)) {
            spdlog::error("CORTAO: the frame is {}x{} but the graph's resources were made at {}x{} (cortao::Options::renderSize). "
                "Its passes skip such frames; rebuild the graph when the render size changes",
                value->renderSize.x, value->renderSize.y, size.x, size.y);
        }
        return std::nullopt;
    };
}

} // namespace org::cortao::detail
