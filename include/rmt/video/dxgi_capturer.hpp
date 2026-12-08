#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <vector>

namespace rdp::video {

struct Rect {
    std::int32_t left = 0;
    std::int32_t top = 0;
    std::int32_t right = 0;
    std::int32_t bottom = 0;

    [[nodiscard]] constexpr std::int32_t Width() const noexcept { return right - left; }
    [[nodiscard]] constexpr std::int32_t Height() const noexcept { return bottom - top; }
    [[nodiscard]] constexpr bool IsEmpty() const noexcept { return Width() <= 0 || Height() <= 0; }
};

struct CapturedFrame {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t stride = 0;
    std::vector<std::uint8_t> bgra_pixels;
    std::vector<Rect> dirty_rects;
    bool is_full_frame = false;
};

class DxgiCapturer {
public:
    DxgiCapturer();
    ~DxgiCapturer();

    DxgiCapturer(const DxgiCapturer&) = delete;
    DxgiCapturer& operator=(const DxgiCapturer&) = delete;

    [[nodiscard]] std::expected<void, std::string> Initialize(std::uint32_t output_index = 0);
    [[nodiscard]] std::expected<bool, std::string> CaptureFrame(CapturedFrame& out_frame, std::uint32_t timeout_ms = 16);
    [[nodiscard]] std::expected<void, std::string> ReinitializeOnDesktopSwitch();

    [[nodiscard]] std::uint32_t GetWidth() const noexcept { return width_; }
    [[nodiscard]] std::uint32_t GetHeight() const noexcept { return height_; }
    void Shutdown() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    std::uint32_t output_index_ = 0;
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    bool force_full_frame_ = true;
};

} // namespace rdp::video
