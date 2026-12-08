#include "rmt/input/master_capture.hpp"

#include <algorithm>
#include <cstring>

namespace rdp::input {

InputPacket MasterCapture::HandleMouseMove(
    int client_x,
    int client_y,
    int viewport_x,
    int viewport_y,
    int viewport_w,
    int viewport_h
) const noexcept {
    InputPacket pkt{};
    pkt.type = InputEventType::MouseMove;

    if (viewport_w <= 0 || viewport_h <= 0) {
        return pkt;
    }

    const double rel_x = static_cast<double>(client_x - viewport_x) / static_cast<double>(viewport_w);
    const double rel_y = static_cast<double>(client_y - viewport_y) / static_cast<double>(viewport_h);

    const double clamped_x = std::clamp(rel_x, 0.0, 1.0);
    const double clamped_y = std::clamp(rel_y, 0.0, 1.0);

    pkt.norm_x = static_cast<std::uint16_t>(clamped_x * 65535.0);
    pkt.norm_y = static_cast<std::uint16_t>(clamped_y * 65535.0);
    return pkt;
}

InputPacket MasterCapture::HandleMouseButton(
    MouseButton button,
    bool is_down,
    std::uint16_t norm_x,
    std::uint16_t norm_y
) const noexcept {
    InputPacket pkt{};
    pkt.type = is_down ? InputEventType::MouseButtonDown : InputEventType::MouseButtonUp;
    pkt.norm_x = norm_x;
    pkt.norm_y = norm_y;
    pkt.code = static_cast<std::uint16_t>(button);
    return pkt;
}

InputPacket MasterCapture::HandleMouseWheel(
    std::int16_t delta,
    bool is_horizontal,
    std::uint16_t norm_x,
    std::uint16_t norm_y
) const noexcept {
    InputPacket pkt{};
    pkt.type = InputEventType::MouseWheel;
    pkt.flags = is_horizontal ? 1 : 0;
    pkt.norm_x = norm_x;
    pkt.norm_y = norm_y;
    pkt.wheel_delta = delta;
    return pkt;
}

InputPacket MasterCapture::HandleWin32KeyMessage(
    std::uint32_t vk_code,
    std::int64_t lparam,
    bool is_down
) const noexcept {
    std::uint16_t scan_code = static_cast<std::uint16_t>((lparam >> 16) & 0xFF);
    bool is_extended = ((lparam >> 24) & 1) != 0;

#ifdef _WIN32
    if (scan_code == 0) {
        const UINT mapped = MapVirtualKeyW(vk_code, MAPVK_VK_TO_VSC_EX);
        scan_code = static_cast<std::uint16_t>(mapped & 0xFF);
        if ((mapped & 0xFF00) == 0xE000) {
            is_extended = true;
        }
    }
#else
    (void)vk_code;
#endif

    return MakeKeyPacket(scan_code, is_extended, is_down);
}

InputPacket MasterCapture::MakeKeyPacket(
    std::uint16_t scan_code,
    bool is_extended,
    bool is_down
) noexcept {
    InputPacket pkt{};
    pkt.type = is_down ? InputEventType::KeyDown : InputEventType::KeyUp;
    pkt.flags = is_extended ? 1 : 0;
    pkt.code = scan_code;
    return pkt;
}

std::vector<std::uint8_t> MasterCapture::Serialize(const InputPacket& packet) {
    std::vector<std::uint8_t> buffer(sizeof(InputPacket));
    std::memcpy(buffer.data(), &packet, sizeof(InputPacket));
    return buffer;
}

std::expected<InputPacket, std::string> MasterCapture::Deserialize(std::span<const std::uint8_t> data) {
    if (data.size() < sizeof(InputPacket)) {
        return std::unexpected("Недостаточный размер буфера для десериализации InputPacket.");
    }
    InputPacket pkt{};
    std::memcpy(&pkt, data.data(), sizeof(InputPacket));
    return pkt;
}

} // namespace rdp::input
