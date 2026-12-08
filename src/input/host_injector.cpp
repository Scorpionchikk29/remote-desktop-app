#include "rmt/input/host_injector.hpp"

#include <format>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace rdp::input {

HostInjector::~HostInjector() {
    ReleaseAllKeys();
}

std::expected<void, std::string> HostInjector::ProcessPacket(const InputPacket& packet) {
    switch (packet.type) {
        case InputEventType::MouseMove:
            return InjectMouseMove(packet.norm_x, packet.norm_y);

        case InputEventType::MouseButtonDown:
            return InjectMouseClick(
                static_cast<MouseButton>(packet.code),
                true,
                packet.norm_x,
                packet.norm_y
            );

        case InputEventType::MouseButtonUp:
            return InjectMouseClick(
                static_cast<MouseButton>(packet.code),
                false,
                packet.norm_x,
                packet.norm_y
            );

        case InputEventType::MouseWheel:
            return InjectMouseWheel(
                packet.wheel_delta,
                (packet.flags & 1) != 0,
                packet.norm_x,
                packet.norm_y
            );

        case InputEventType::KeyDown:
            return InjectKeyEvent(packet.code, (packet.flags & 1) != 0, true);

        case InputEventType::KeyUp:
            return InjectKeyEvent(packet.code, (packet.flags & 1) != 0, false);
    }

    return std::unexpected("Неизвестный тип события ввода.");
}

std::expected<void, std::string> HostInjector::InjectMouseMove(
    std::uint16_t norm_x,
    std::uint16_t norm_y
) {
#ifdef _WIN32
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dx = static_cast<LONG>(norm_x);
    input.mi.dy = static_cast<LONG>(norm_y);
    input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;

    if (SendInput(1, &input, sizeof(INPUT)) != 1) {
        return std::unexpected(std::format("SendInput(MouseMove) failed (code {})", GetLastError()));
    }
    return {};
#else
    (void)norm_x;
    (void)norm_y;
    return std::unexpected("HostInjector поддерживается только на Windows.");
#endif
}

std::expected<void, std::string> HostInjector::InjectMouseClick(
    MouseButton button,
    bool is_down,
    std::uint16_t norm_x,
    std::uint16_t norm_y
) {
#ifdef _WIN32
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dx = static_cast<LONG>(norm_x);
    input.mi.dy = static_cast<LONG>(norm_y);
    input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;

    switch (button) {
        case MouseButton::Left:
            input.mi.dwFlags |= is_down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
            break;
        case MouseButton::Right:
            input.mi.dwFlags |= is_down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
            break;
        case MouseButton::Middle:
            input.mi.dwFlags |= is_down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
            break;
        case MouseButton::X1:
            input.mi.dwFlags |= is_down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
            input.mi.mouseData = XBUTTON1;
            break;
        case MouseButton::X2:
            input.mi.dwFlags |= is_down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
            input.mi.mouseData = XBUTTON2;
            break;
        case MouseButton::None:
            return {};
    }

    {
        std::scoped_lock lock(state_mutex_);
        if (is_down) {
            pressed_buttons_.insert(button);
        } else {
            pressed_buttons_.erase(button);
        }
    }

    if (SendInput(1, &input, sizeof(INPUT)) != 1) {
        return std::unexpected(std::format("SendInput(MouseClick) failed (code {})", GetLastError()));
    }
    return {};
#else
    (void)button;
    (void)is_down;
    (void)norm_x;
    (void)norm_y;
    return std::unexpected("HostInjector поддерживается только на Windows.");
#endif
}

std::expected<void, std::string> HostInjector::InjectMouseWheel(
    std::int16_t delta,
    bool is_horizontal,
    std::uint16_t norm_x,
    std::uint16_t norm_y
) {
#ifdef _WIN32
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dx = static_cast<LONG>(norm_x);
    input.mi.dy = static_cast<LONG>(norm_y);
    input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK |
                       (is_horizontal ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL);
    input.mi.mouseData = static_cast<DWORD>(delta);

    if (SendInput(1, &input, sizeof(INPUT)) != 1) {
        return std::unexpected(std::format("SendInput(MouseWheel) failed (code {})", GetLastError()));
    }
    return {};
#else
    (void)delta;
    (void)is_horizontal;
    (void)norm_x;
    (void)norm_y;
    return std::unexpected("HostInjector поддерживается только на Windows.");
#endif
}

std::expected<void, std::string> HostInjector::InjectKeyEvent(
    std::uint16_t scan_code,
    bool is_extended,
    bool is_down
) {
#ifdef _WIN32
    if (scan_code == 0) {
        return {};
    }

    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wScan = scan_code;
    input.ki.dwFlags = KEYEVENTF_SCANCODE;

    if (is_extended) {
        input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    }
    if (!is_down) {
        input.ki.dwFlags |= KEYEVENTF_KEYUP;
    }

    const std::uint32_t key_id = (is_extended ? 0x10000u : 0u) | static_cast<std::uint32_t>(scan_code);
    {
        std::scoped_lock lock(state_mutex_);
        if (is_down) {
            pressed_keys_.insert(key_id);
        } else {
            pressed_keys_.erase(key_id);
        }
    }

    if (SendInput(1, &input, sizeof(INPUT)) != 1) {
        return std::unexpected(std::format("SendInput(KeyEvent) failed (code {})", GetLastError()));
    }
    return {};
#else
    (void)scan_code;
    (void)is_extended;
    (void)is_down;
    return std::unexpected("HostInjector поддерживается только на Windows.");
#endif
}

void HostInjector::ReleaseAllKeys() {
#ifdef _WIN32
    std::vector<INPUT> inputs;

    {
        std::scoped_lock lock(state_mutex_);
        inputs.reserve(pressed_keys_.size() + pressed_buttons_.size());

        for (std::uint32_t key_id : pressed_keys_) {
            INPUT in{};
            in.type = INPUT_KEYBOARD;
            in.ki.wScan = static_cast<WORD>(key_id & 0xFFFFu);
            in.ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
            if ((key_id & 0x10000u) != 0) {
                in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
            }
            inputs.push_back(in);
        }
        pressed_keys_.clear();

        for (MouseButton btn : pressed_buttons_) {
            INPUT in{};
            in.type = INPUT_MOUSE;
            switch (btn) {
                case MouseButton::Left:
                    in.mi.dwFlags = MOUSEEVENTF_LEFTUP;
                    break;
                case MouseButton::Right:
                    in.mi.dwFlags = MOUSEEVENTF_RIGHTUP;
                    break;
                case MouseButton::Middle:
                    in.mi.dwFlags = MOUSEEVENTF_MIDDLEUP;
                    break;
                case MouseButton::X1:
                    in.mi.dwFlags = MOUSEEVENTF_XUP;
                    in.mi.mouseData = XBUTTON1;
                    break;
                case MouseButton::X2:
                    in.mi.dwFlags = MOUSEEVENTF_XUP;
                    in.mi.mouseData = XBUTTON2;
                    break;
                case MouseButton::None:
                    continue;
            }
            inputs.push_back(in);
        }
        pressed_buttons_.clear();
    }

    if (!inputs.empty()) {
        SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
    }
#endif
}

} // namespace rdp::input
