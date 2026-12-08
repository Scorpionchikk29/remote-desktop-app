#include "rmt/video/dxgi_capturer.hpp"
#include "rmt/common/app_context.hpp"
#include <cstring>
#include <format>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <windows.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace rdp::video {

struct DxgiCapturer::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> duplication;
    ComPtr<ID3D11Texture2D> staging_texture;
    std::vector<std::uint8_t> metadata_buffer;
    bool use_gdi_fallback = false;
};

DxgiCapturer::DxgiCapturer() : impl_(std::make_unique<Impl>()) {}

DxgiCapturer::~DxgiCapturer() {
    Shutdown();
}

void DxgiCapturer::Shutdown() noexcept {
    if (impl_) {
        impl_->duplication.Reset();
        impl_->staging_texture.Reset();
        impl_->context.Reset();
        impl_->device.Reset();
        impl_->use_gdi_fallback = false;
    }
    width_ = 0;
    height_ = 0;
}

std::expected<void, std::string> DxgiCapturer::Initialize(std::uint32_t output_index) {
    Shutdown();
    output_index_ = output_index;

    constexpr D3D_FEATURE_LEVEL feature_levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0
    };
    D3D_FEATURE_LEVEL created_level{};
    HRESULT hr = D3D11CreateDevice(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        feature_levels,
        static_cast<UINT>(std::size(feature_levels)),
        D3D11_SDK_VERSION,
        &impl_->device,
        &created_level,
        &impl_->context
    );

    bool dxgi_ok = false;
    if (SUCCEEDED(hr)) {
        ComPtr<IDXGIDevice> dxgi_device;
        ComPtr<IDXGIAdapter> dxgi_adapter;
        ComPtr<IDXGIOutput> dxgi_output;
        ComPtr<IDXGIOutput1> dxgi_output1;

        if (SUCCEEDED(impl_->device.As(&dxgi_device)) &&
            SUCCEEDED(dxgi_device->GetParent(IID_PPV_ARGS(&dxgi_adapter))) &&
            SUCCEEDED(dxgi_adapter->EnumOutputs(output_index_, &dxgi_output)) &&
            SUCCEEDED(dxgi_output.As(&dxgi_output1))) {

            hr = dxgi_output1->DuplicateOutput(impl_->device.Get(), &impl_->duplication);
            if (SUCCEEDED(hr)) {
                DXGI_OUTDUPL_DESC dupl_desc{};
                impl_->duplication->GetDesc(&dupl_desc);
                width_ = dupl_desc.ModeDesc.Width;
                height_ = dupl_desc.ModeDesc.Height;

                D3D11_TEXTURE2D_DESC staging_desc{};
                staging_desc.Width = width_;
                staging_desc.Height = height_;
                staging_desc.MipLevels = 1;
                staging_desc.ArraySize = 1;
                staging_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                staging_desc.SampleDesc.Count = 1;
                staging_desc.Usage = D3D11_USAGE_STAGING;
                staging_desc.BindFlags = 0;
                staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

                if (SUCCEEDED(impl_->device->CreateTexture2D(&staging_desc, nullptr, &impl_->staging_texture))) {
                    dxgi_ok = true;
                }
            }
        }
    }

    if (!dxgi_ok) {
        // Откат на GDI BitBlt (работает в VirtualBox, VMware, RDP и без аппаратного WDDM)
        impl_->duplication.Reset();
        impl_->staging_texture.Reset();
        impl_->use_gdi_fallback = true;
        width_ = static_cast<std::uint32_t>(GetSystemMetrics(SM_CXSCREEN));
        height_ = static_cast<std::uint32_t>(GetSystemMetrics(SM_CYSCREEN));
        if (width_ == 0 || height_ == 0) {
            return std::unexpected("Не удалось определить разрешение экрана для GDI-захвата.");
        }
        force_full_frame_ = true;
        common::LogWarn(std::format("DXGI недоступен (0x{:08X}), включён GDI-захват: {}x{}", static_cast<std::uint32_t>(hr), width_, height_));
        return {};
    }

    force_full_frame_ = true;
    common::LogInfo(std::format("DXGI захват инициализирован: {}x{}", width_, height_));
    return {};
}

std::expected<void, std::string> DxgiCapturer::ReinitializeOnDesktopSwitch() {
    HDESK desktop = OpenInputDesktop(0, FALSE, GENERIC_ALL);
    if (desktop != nullptr) {
        SetThreadDesktop(desktop);
        CloseDesktop(desktop);
    }
    return Initialize(output_index_);
}

std::expected<bool, std::string> DxgiCapturer::CaptureFrame(CapturedFrame& out_frame, std::uint32_t timeout_ms) {
    if (impl_->use_gdi_fallback) {
        HDESK desk = OpenInputDesktop(0, FALSE, GENERIC_ALL);
        if (desk != nullptr) {
            SetThreadDesktop(desk);
            CloseDesktop(desk);
        }
        const std::uint32_t cur_w = static_cast<std::uint32_t>(GetSystemMetrics(SM_CXSCREEN));
        const std::uint32_t cur_h = static_cast<std::uint32_t>(GetSystemMetrics(SM_CYSCREEN));
        if (cur_w != width_ || cur_h != height_) {
            width_ = cur_w;
            height_ = cur_h;
            force_full_frame_ = true;
        }
        if (width_ == 0 || height_ == 0) return false;

        HDC screen_dc = GetDC(nullptr);
        if (!screen_dc) return false;
        HDC mem_dc = CreateCompatibleDC(screen_dc);
        HBITMAP bmp = CreateCompatibleBitmap(screen_dc, static_cast<int>(width_), static_cast<int>(height_));
        HGDIOBJ old_obj = SelectObject(mem_dc, bmp);

        BitBlt(mem_dc, 0, 0, static_cast<int>(width_), static_cast<int>(height_), screen_dc, 0, 0, SRCCOPY | CAPTUREBLT);

        BITMAPINFOHEADER bi{};
        bi.biSize = sizeof(BITMAPINFOHEADER);
        bi.biWidth = static_cast<LONG>(width_);
        bi.biHeight = -static_cast<LONG>(height_); // top-down BGRA
        bi.biPlanes = 1;
        bi.biBitCount = 32;
        bi.biCompression = BI_RGB;

        out_frame.width = width_;
        out_frame.height = height_;
        out_frame.stride = width_ * 4;
        out_frame.bgra_pixels.resize(static_cast<std::size_t>(out_frame.stride) * height_);
        out_frame.dirty_rects.clear();
        out_frame.dirty_rects.push_back(Rect{ 0, 0, static_cast<std::int32_t>(width_), static_cast<std::int32_t>(height_) });
        out_frame.is_full_frame = force_full_frame_;
        force_full_frame_ = false;

        GetDIBits(mem_dc, bmp, 0, height_, out_frame.bgra_pixels.data(), reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS);

        SelectObject(mem_dc, old_obj);
        DeleteObject(bmp);
        DeleteDC(mem_dc);
        ReleaseDC(nullptr, screen_dc);
        return true;
    }

    if (!impl_->duplication) {
        if (auto res = ReinitializeOnDesktopSwitch(); !res) {
            return std::unexpected(res.error());
        }
    }

    DXGI_OUTDUPL_FRAME_INFO frame_info{};
    ComPtr<IDXGIResource> desktop_resource;
    HRESULT hr = impl_->duplication->AcquireNextFrame(timeout_ms, &frame_info, &desktop_resource);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        return false;
    }
    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
        common::LogWarn("DXGI доступ к рабочему столу потерян, переинициализация...");
        impl_->duplication.Reset();
        if (auto res = ReinitializeOnDesktopSwitch(); !res) {
            return std::unexpected(res.error());
        }
        return false;
    }
    if (FAILED(hr)) {
        return std::unexpected(std::format("AcquireNextFrame failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    struct FrameReleaser {
        IDXGIOutputDuplication* dup;
        ~FrameReleaser() { if (dup) dup->ReleaseFrame(); }
    } releaser{ impl_->duplication.Get() };

    if (frame_info.LastPresentTime.QuadPart == 0 && !force_full_frame_) {
        return false;
    }

    out_frame.width = width_;
    out_frame.height = height_;
    out_frame.stride = width_ * 4;
    out_frame.dirty_rects.clear();
    out_frame.is_full_frame = force_full_frame_;

    if (!force_full_frame_ && frame_info.TotalMetadataBufferSize > 0) {
        if (impl_->metadata_buffer.size() < frame_info.TotalMetadataBufferSize) {
            impl_->metadata_buffer.resize(frame_info.TotalMetadataBufferSize);
        }
        UINT move_rects_size = frame_info.TotalMetadataBufferSize;
        hr = impl_->duplication->GetFrameMoveRects(
            move_rects_size,
            reinterpret_cast<DXGI_OUTDUPL_MOVE_RECT*>(impl_->metadata_buffer.data()),
            &move_rects_size
        );
        if (SUCCEEDED(hr)) {
            const UINT count = move_rects_size / sizeof(DXGI_OUTDUPL_MOVE_RECT);
            const auto* moves = reinterpret_cast<const DXGI_OUTDUPL_MOVE_RECT*>(impl_->metadata_buffer.data());
            for (UINT i = 0; i < count; ++i) {
                out_frame.dirty_rects.push_back(Rect{
                    moves[i].DestinationRect.left,
                    moves[i].DestinationRect.top,
                    moves[i].DestinationRect.right,
                    moves[i].DestinationRect.bottom
                });
            }
        }

        UINT dirty_rects_size = frame_info.TotalMetadataBufferSize;
        hr = impl_->duplication->GetFrameDirtyRects(
            dirty_rects_size,
            reinterpret_cast<RECT*>(impl_->metadata_buffer.data()),
            &dirty_rects_size
        );
        if (SUCCEEDED(hr)) {
            const UINT count = dirty_rects_size / sizeof(RECT);
            const auto* dirties = reinterpret_cast<const RECT*>(impl_->metadata_buffer.data());
            for (UINT i = 0; i < count; ++i) {
                out_frame.dirty_rects.push_back(Rect{
                    dirties[i].left,
                    dirties[i].top,
                    dirties[i].right,
                    dirties[i].bottom
                });
            }
        }
    }

    if (out_frame.dirty_rects.empty()) {
        out_frame.is_full_frame = true;
        out_frame.dirty_rects.push_back(Rect{ 0, 0, static_cast<std::int32_t>(width_), static_cast<std::int32_t>(height_) });
    }

    ComPtr<ID3D11Texture2D> acquired_tex;
    if (FAILED(desktop_resource.As(&acquired_tex))) {
        return std::unexpected("Не удалось привести IDXGIResource к ID3D11Texture2D.");
    }

    impl_->context->CopyResource(impl_->staging_texture.Get(), acquired_tex.Get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = impl_->context->Map(impl_->staging_texture.Get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr)) {
        return std::unexpected(std::format("Map staging texture failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    const std::size_t total_bytes = static_cast<std::size_t>(out_frame.stride) * height_;
    out_frame.bgra_pixels.resize(total_bytes);
    const auto* src = static_cast<const std::uint8_t*>(mapped.pData);
    auto* dst = out_frame.bgra_pixels.data();
    for (std::uint32_t y = 0; y < height_; ++y) {
        std::memcpy(dst + static_cast<std::size_t>(y) * out_frame.stride,
                    src + static_cast<std::size_t>(y) * mapped.RowPitch,
                    out_frame.stride);
    }

    impl_->context->Unmap(impl_->staging_texture.Get(), 0);
    force_full_frame_ = false;
    return true;
}

} // namespace rdp::video
