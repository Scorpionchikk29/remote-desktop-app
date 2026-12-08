#include "rmt/video/gpu_renderer.hpp"

#include <algorithm>
#include <format>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <windows.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace rdp::video {

namespace {

constexpr const char* kShaderSource = R"(
struct VS_OUT {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VS_OUT VSMain(uint id : SV_VertexID) {
    VS_OUT output;
    float2 uv = float2((id << 1) & 2, id & 2);
    output.uv = float2(uv.x, 1.0f - uv.y);
    output.pos = float4(uv * 2.0f - 1.0f, 0.0f, 1.0f);
    return output;
}

Texture2D screenTex : register(t0);
SamplerState linearSampler : register(s0);

float4 PSMain(VS_OUT input) : SV_TARGET {
    return float4(screenTex.Sample(linearSampler, input.uv).rgb, 1.0f);
}
)";

} // namespace

struct GpuRenderer::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> swap_chain;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11Texture2D> desktop_texture;
    ComPtr<ID3D11ShaderResourceView> desktop_srv;
};

GpuRenderer::GpuRenderer() : impl_(std::make_unique<Impl>()) {}

GpuRenderer::~GpuRenderer() {
    Shutdown();
}

void GpuRenderer::Shutdown() noexcept {
    if (impl_) {
        impl_->desktop_srv.Reset();
        impl_->desktop_texture.Reset();
        impl_->sampler.Reset();
        impl_->ps.Reset();
        impl_->vs.Reset();
        impl_->rtv.Reset();
        impl_->swap_chain.Reset();
        impl_->context.Reset();
        impl_->device.Reset();
    }
}

void* GpuRenderer::GetDesktopSrv() const noexcept {
    return impl_ ? static_cast<void*>(impl_->desktop_srv.Get()) : nullptr;
}

ID3D11Device* GpuRenderer::GetDevice() const noexcept {
    return impl_ ? impl_->device.Get() : nullptr;
}

ID3D11DeviceContext* GpuRenderer::GetContext() const noexcept {
    return impl_ ? impl_->context.Get() : nullptr;
}

std::expected<void, std::string> GpuRenderer::InitializeSwapChain(void* hwnd, std::uint32_t window_width, std::uint32_t window_height) {
    Shutdown();
    window_width_ = std::max(1u, window_width);
    window_height_ = std::max(1u, window_height);

    DXGI_SWAP_CHAIN_DESC scd{};
    scd.BufferCount = 2;
    scd.BufferDesc.Width = window_width_;
    scd.BufferDesc.Height = window_height_;
    scd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.BufferDesc.RefreshRate.Numerator = 60;
    scd.BufferDesc.RefreshRate.Denominator = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.OutputWindow = static_cast<HWND>(hwnd);
    scd.SampleDesc.Count = 1;
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    constexpr D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL created_level{};

    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        0,
        levels,
        1,
        D3D11_SDK_VERSION,
        &scd,
        &impl_->swap_chain,
        &impl_->device,
        &created_level,
        &impl_->context
    );

    if (FAILED(hr)) {
        return std::unexpected(std::format("D3D11CreateDeviceAndSwapChain failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    ComPtr<ID3D11Texture2D> back_buffer;
    if (FAILED(impl_->swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer)))) {
        return std::unexpected("Не удалось получить back buffer SwapChain.");
    }

    if (FAILED(impl_->device->CreateRenderTargetView(back_buffer.Get(), nullptr, &impl_->rtv))) {
        return std::unexpected("Не удалось создать RenderTargetView.");
    }

    ComPtr<ID3DBlob> vs_blob;
    ComPtr<ID3DBlob> ps_blob;
    ComPtr<ID3DBlob> err_blob;

    if (FAILED(D3DCompile(kShaderSource, std::strlen(kShaderSource), nullptr, nullptr, nullptr, "VSMain", "vs_5_0", 0, 0, &vs_blob, &err_blob))) {
        return std::unexpected("Ошибка компиляции вершинного шейдера.");
    }
    if (FAILED(D3DCompile(kShaderSource, std::strlen(kShaderSource), nullptr, nullptr, nullptr, "PSMain", "ps_5_0", 0, 0, &ps_blob, &err_blob))) {
        return std::unexpected("Ошибка компиляции пиксельного шейдера.");
    }

    impl_->device->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &impl_->vs);
    impl_->device->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &impl_->ps);

    D3D11_SAMPLER_DESC samp_desc{};
    samp_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samp_desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    impl_->device->CreateSamplerState(&samp_desc, &impl_->sampler);

    RecalculateViewport();
    return {};
}

std::expected<void, std::string> GpuRenderer::EnsureDesktopTexture(std::uint32_t desktop_width, std::uint32_t desktop_height) {
    if (desktop_width == 0 || desktop_height == 0) {
        return std::unexpected("Некорректное разрешение удалённого экрана.");
    }

    if (impl_->desktop_texture && desktop_width_ == desktop_width && desktop_height_ == desktop_height) {
        return {};
    }

    impl_->desktop_srv.Reset();
    impl_->desktop_texture.Reset();

    desktop_width_ = desktop_width;
    desktop_height_ = desktop_height;

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desktop_width_;
    desc.Height = desktop_height_;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    HRESULT hr = impl_->device->CreateTexture2D(&desc, nullptr, &impl_->desktop_texture);
    if (FAILED(hr)) {
        return std::unexpected(std::format("CreateTexture2D(desktop) failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    hr = impl_->device->CreateShaderResourceView(impl_->desktop_texture.Get(), nullptr, &impl_->desktop_srv);
    if (FAILED(hr)) {
        return std::unexpected(std::format("CreateShaderResourceView failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    RecalculateViewport();
    return {};
}

void GpuRenderer::UpdateTileRegion(
    std::uint32_t x,
    std::uint32_t y,
    std::uint32_t width,
    std::uint32_t height,
    std::span<const std::uint8_t> bgra_pixels,
    std::uint32_t row_pitch
) {
    (void)row_pitch;
    if (width == 0 || height == 0 || bgra_pixels.empty()) {
        return;
    }
    PendingTileUpdate upd{};
    upd.scr_w = desktop_width_;
    upd.scr_h = desktop_height_;
    upd.x = x;
    upd.y = y;
    upd.width = width;
    upd.height = height;
    upd.pixels.assign(bgra_pixels.begin(), bgra_pixels.end());

    std::scoped_lock lock(pending_mutex_);
    pending_tiles_.push_back(std::move(upd));
}

void GpuRenderer::FlushPendingTiles() {
    std::vector<PendingTileUpdate> batch;
    {
        std::scoped_lock lock(pending_mutex_);
        if (pending_tiles_.empty()) return;
        batch.swap(pending_tiles_);
    }
    for (const auto& t : batch) {
        if (t.scr_w > 0 && t.scr_h > 0) {
            (void)EnsureDesktopTexture(t.scr_w, t.scr_h);
        }
        if (!impl_->desktop_texture) continue;
        if (t.x + t.width > desktop_width_ || t.y + t.height > desktop_height_) continue;

        D3D11_BOX box{};
        box.left = t.x;
        box.top = t.y;
        box.front = 0;
        box.right = t.x + t.width;
        box.bottom = t.y + t.height;
        box.back = 1;

        impl_->context->UpdateSubresource(
            impl_->desktop_texture.Get(),
            0,
            &box,
            t.pixels.data(),
            t.width * 4,
            0
        );
        ++updated_tiles_count_;
    }
}

void GpuRenderer::RenderFrame(const OverlayRenderCallback& overlay_cb) {
    if (!impl_->swap_chain || !impl_->rtv) {
        return;
    }
    FlushPendingTiles();

    constexpr float clear_color[4] = { 0.08f, 0.09f, 0.11f, 1.0f };
    impl_->context->OMSetRenderTargets(1, impl_->rtv.GetAddressOf(), nullptr);
    impl_->context->ClearRenderTargetView(impl_->rtv.Get(), clear_color);

    if (impl_->desktop_srv && !viewport_rect_.IsEmpty()) {
        D3D11_VIEWPORT vp{};
        vp.TopLeftX = static_cast<float>(viewport_rect_.left);
        vp.TopLeftY = static_cast<float>(viewport_rect_.top);
        vp.Width = static_cast<float>(viewport_rect_.Width());
        vp.Height = static_cast<float>(viewport_rect_.Height());
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;

        impl_->context->RSSetViewports(1, &vp);
        impl_->context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        impl_->context->IASetInputLayout(nullptr);
        impl_->context->VSSetShader(impl_->vs.Get(), nullptr, 0);
        impl_->context->PSSetShader(impl_->ps.Get(), nullptr, 0);
        impl_->context->PSSetShaderResources(0, 1, impl_->desktop_srv.GetAddressOf());
        impl_->context->PSSetSamplers(0, 1, impl_->sampler.GetAddressOf());
        impl_->context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        impl_->context->RSSetState(nullptr);
        impl_->context->OMSetDepthStencilState(nullptr, 0);
        impl_->context->Draw(3, 0);
    }

    if (overlay_cb) {
        D3D11_VIEWPORT full_vp{ 0.0f, 0.0f, static_cast<float>(window_width_), static_cast<float>(window_height_), 0.0f, 1.0f };
        impl_->context->RSSetViewports(1, &full_vp);
        overlay_cb();
    }

    impl_->swap_chain->Present(1, 0);
}

std::expected<void, std::string> GpuRenderer::ResizeBuffers(std::uint32_t new_width, std::uint32_t new_height) {
    if (!impl_->swap_chain || new_width == 0 || new_height == 0) {
        return {};
    }

    window_width_ = new_width;
    window_height_ = new_height;

    impl_->context->OMSetRenderTargets(0, nullptr, nullptr);
    impl_->rtv.Reset();

    HRESULT hr = impl_->swap_chain->ResizeBuffers(0, window_width_, window_height_, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) {
        return std::unexpected(std::format("SwapChain ResizeBuffers failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    ComPtr<ID3D11Texture2D> back_buffer;
    if (FAILED(impl_->swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer)))) {
        return std::unexpected("Не удалось получить back buffer после ресайза.");
    }

    if (FAILED(impl_->device->CreateRenderTargetView(back_buffer.Get(), nullptr, &impl_->rtv))) {
        return std::unexpected("Не удалось пересоздать RenderTargetView.");
    }

    RecalculateViewport();
    return {};
}

void GpuRenderer::RecalculateViewport() noexcept {
    if (desktop_width_ == 0 || desktop_height_ == 0 || window_width_ == 0 || window_height_ == 0) {
        viewport_rect_ = Rect{ 0, 0, static_cast<std::int32_t>(window_width_), static_cast<std::int32_t>(window_height_) };
        return;
    }

    const double desktop_aspect = static_cast<double>(desktop_width_) / static_cast<double>(desktop_height_);
    const double window_aspect = static_cast<double>(window_width_) / static_cast<double>(window_height_);

    std::int32_t vp_w = static_cast<std::int32_t>(window_width_);
    std::int32_t vp_h = static_cast<std::int32_t>(window_height_);

    if (window_aspect > desktop_aspect) {
        vp_w = static_cast<std::int32_t>(window_height_ * desktop_aspect);
    } else {
        vp_h = static_cast<std::int32_t>(window_width_ / desktop_aspect);
    }

    const std::int32_t offset_x = (static_cast<std::int32_t>(window_width_) - vp_w) / 2;
    const std::int32_t offset_y = (static_cast<std::int32_t>(window_height_) - vp_h) / 2;
    viewport_rect_ = Rect{ offset_x, offset_y, offset_x + vp_w, offset_y + vp_h };
}

bool GpuRenderer::MapWindowToRemoteCoords(
    std::int32_t win_x,
    std::int32_t win_y,
    std::uint16_t& out_norm_x,
    std::uint16_t& out_norm_y
) const noexcept {
    if (viewport_rect_.IsEmpty()) {
        return false;
    }

    const std::int32_t clamped_x = std::clamp(win_x, viewport_rect_.left, viewport_rect_.right - 1);
    const std::int32_t clamped_y = std::clamp(win_y, viewport_rect_.top, viewport_rect_.bottom - 1);

    const double rel_x = static_cast<double>(clamped_x - viewport_rect_.left) / static_cast<double>(viewport_rect_.Width());
    const double rel_y = static_cast<double>(clamped_y - viewport_rect_.top) / static_cast<double>(viewport_rect_.Height());

    out_norm_x = static_cast<std::uint16_t>(std::clamp(rel_x * 65535.0, 0.0, 65535.0));
    out_norm_y = static_cast<std::uint16_t>(std::clamp(rel_y * 65535.0, 0.0, 65535.0));
    return true;
}

} // namespace rdp::video
