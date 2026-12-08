#pragma once

#include "rmt/input/master_capture.hpp"

#include <cstdint>
#include <expected>
#include <mutex>
#include <string>
#include <unordered_set>

namespace rdp::input {

class HostInjector {
public:
    HostInjector() = default;
    ~HostInjector();

    HostInjector(const HostInjector&) = delete;
    HostInjector& operator=(const HostInjector&) = delete;

    // Единая точка входа для применения входящего пакета ввода
    [[nodiscard]] std::expected<void, std::string> ProcessPacket(const InputPacket& packet);

    // Инъекция перемещения курсора (нормализованные координаты 0..65535)
    [[nodiscard]] std::expected<void, std::string> InjectMouseMove(
        std::uint16_t norm_x,
        std::uint16_t norm_y
    );

    // Инъекция нажатия/отпускания кнопок мыши
    [[nodiscard]] std::expected<void, std::string> InjectMouseClick(
        MouseButton button,
        bool is_down,
        std::uint16_t norm_x,
        std::uint16_t norm_y
    );

    // Инъекция вертикальной или горизонтальной прокрутки колеса мыши
    [[nodiscard]] std::expected<void, std::string> InjectMouseWheel(
        std::int16_t delta,
        bool is_horizontal,
        std::uint16_t norm_x,
        std::uint16_t norm_y
    );

    // Инъекция нажатия/отпускания клавиши по аппаратному скан-коду
    [[nodiscard]] std::expected<void, std::string> InjectKeyEvent(
        std::uint16_t scan_code,
        bool is_extended,
        bool is_down
    );

    // Принудительно отпускает все зажатые клавиши и кнопки мыши (вызывать при разрыве сессии)
    void ReleaseAllKeys();

private:
    std::mutex state_mutex_;
    // Упакованный ключ: (is_extended ? 0x10000 : 0) | scan_code
    std::unordered_set<std::uint32_t> pressed_keys_;
    std::unordered_set<MouseButton> pressed_buttons_;
};

} // namespace rdp::input
