#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>

#include "rmt/video/dxgi_capturer.hpp"

struct ID3D11Device;
struct ID3D11DeviceContext;

namespace rdp::video {

class GpuRenderer {
public:
    using OverlayRenderCallback = std::function<void()>;

    GpuRenderer();
    ~GpuRenderer();

    GpuRenderer(const GpuRenderer&) = delete;
    GpuRenderer& operator=(const GpuRenderer&) = delete;

    [[nodiscard]] std::expected<void, std::string> InitializeSwapChain(void* hwnd, std::uint32_t window_width, std::uint32_t window_height);
    [[nodiscard]] std::expected<void, std::string> EnsureDesktopTexture(std::uint32_t desktop_width, std::uint32_t desktop_height);

    void QueueTileUpdate(
        std::uint32_t scr_w,
        std::uint32_t scr_h,
        std::uint32_t x,
        std::uint32_t y,
        std::uint32_t width,
        std::uint32_t height,
        std::span<const std::uint8_t> bgra_pixels
    ) {
        if (width == 0 || height == 0 || bgra_pixels.empty()) return;
        PendingTileUpdate upd{};
        upd.scr_w = scr_w;
        upd.scr_h = scr_h;
        upd.x = x;
        upd.y = y;
        upd.width = width;
        upd.height = height;
        upd.pixels.assign(bgra_pixels.begin(), bgra_pixels.end());
        std::scoped_lock lock(pending_mutex_);
        pending_tiles_.push_back(std::move(upd));
    }

    void UpdateTileRegion(
        std::uint32_t x,
        std::uint32_t y,
        std::uint32_t width,
        std::uint32_t height,
        std::span<const std::uint8_t> bgra_pixels,
        std::uint32_t row_pitch
    );
    void UpdateTileRegion(
        std::uint32_t x,
        std::uint32_t y,
        std::uint32_t width,
        std::uint32_t height,
        std::span<const std::uint8_t> bgra_pixels
    ) {
        UpdateTileRegion(x, y, width, height, bgra_pixels, width * 4);
    }

    void RenderFrame(const OverlayRenderCallback& overlay_cb = nullptr);
    void RenderFrame(bool /*draw_desktop*/, const OverlayRenderCallback& overlay_cb) {
        RenderFrame(overlay_cb);
    }
    [[nodiscard]] std::expected<void, std::string> ResizeBuffers(std::uint32_t new_width, std::uint32_t new_height);

    // Преобразование координат окна клиента в нормализованные координаты удалённого экрана (0..65535)
    [[nodiscard]] bool MapWindowToRemoteCoords(
        std::int32_t win_x,
        std::int32_t win_y,
        std::uint16_t& out_norm_x,
        std::uint16_t& out_norm_y
    ) const noexcept;

    [[nodiscard]] void* GetDesktopSrv() const noexcept;
    [[nodiscard]] std::uint32_t GetDesktopWidth() const noexcept { return desktop_width_; }
    [[nodiscard]] std::uint32_t GetDesktopHeight() const noexcept { return desktop_height_; }
    [[nodiscard]] std::uint64_t GetUpdatedTileCount() const noexcept { return updated_tiles_count_; }
    [[nodiscard]] ID3D11Device* GetDevice() const noexcept;
    [[nodiscard]] ID3D11DeviceContext* GetContext() const noexcept;
    [[nodiscard]] ID3D11DeviceContext* GetDeviceContext() const noexcept { return GetContext(); }
    [[nodiscard]] Rect GetVideoViewport() const noexcept { return viewport_rect_; }
    void Shutdown() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    std::uint32_t window_width_ = 0;
    std::uint32_t window_height_ = 0;
    std::uint32_t desktop_width_ = 0;
    std::uint32_t desktop_height_ = 0;
    Rect viewport_rect_{};

    void RecalculateViewport() noexcept;
    void FlushPendingTiles();

    struct PendingTileUpdate {
        std::uint32_t scr_w = 0;
        std::uint32_t scr_h = 0;
        std::uint32_t x = 0;
        std::uint32_t y = 0;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::vector<std::uint8_t> pixels;
    };
    std::mutex pending_mutex_;
    std::vector<PendingTileUpdate> pending_tiles_;
    std::uint64_t updated_tiles_count_ = 0;
};

} // namespace rdp::video
