#pragma once

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace rdp::input {

enum class InputEventType : std::uint8_t {
    MouseMove       = 1,
    MouseButtonDown = 2,
    MouseButtonUp   = 3,
    MouseWheel      = 4,
    KeyDown         = 5,
    KeyUp           = 6
};

enum class MouseButton : std::uint8_t {
    None   = 0,
    Left   = 1,
    Right  = 2,
    Middle = 3,
    X1     = 4,
    X2     = 5
};

#pragma pack(push, 1)
struct InputPacket {
    InputEventType type{};
    std::uint8_t flags = 0;         // Для клавиш: 1 = extended (E0), 0 = обычный; для колеса: 1 = горизонтальное
    std::uint16_t norm_x = 0;       // 0..65535
    std::uint16_t norm_y = 0;       // 0..65535
    std::uint16_t code = 0;         // MouseButton или аппаратный ScanCode
    std::int16_t wheel_delta = 0;   // Дельта прокрутки колеса
};
#pragma pack(pop)

static_assert(sizeof(InputPacket) == 10, "InputPacket must be exactly 10 bytes");

class MasterCapture {
public:
    MasterCapture() = default;

    // Преобразование оконных координат в нормализованные (0..65535) с учётом области вывода видео
    [[nodiscard]] InputPacket HandleMouseMove(
        int client_x,
        int client_y,
        int viewport_x,
        int viewport_y,
        int viewport_w,
        int viewport_h
    ) const noexcept;

    [[nodiscard]] InputPacket HandleMouseButton(
        MouseButton button,
        bool is_down,
        std::uint16_t norm_x,
        std::uint16_t norm_y
    ) const noexcept;

    [[nodiscard]] InputPacket HandleMouseWheel(
        std::int16_t delta,
        bool is_horizontal,
        std::uint16_t norm_x,
        std::uint16_t norm_y
    ) const noexcept;

    // Обработка оконного сообщения клавиатуры (WM_KEYDOWN / WM_SYSKEYDOWN / WM_KEYUP / WM_SYSKEYUP)
    [[nodiscard]] InputPacket HandleWin32KeyMessage(
        std::uint32_t vk_code,
        std::int64_t lparam,
        bool is_down
    ) const noexcept;

    // Создание пакета напрямую по скан-коду (используется из SysKeyHook)
    [[nodiscard]] static InputPacket MakeKeyPacket(
        std::uint16_t scan_code,
        bool is_extended,
        bool is_down
    ) noexcept;

    // Бинарная сериализация и десериализация
    [[nodiscard]] static std::vector<std::uint8_t> Serialize(const InputPacket& packet);
    [[nodiscard]] static std::expected<InputPacket, std::string> Deserialize(std::span<const std::uint8_t> data);
};

} // namespace rdp::input
