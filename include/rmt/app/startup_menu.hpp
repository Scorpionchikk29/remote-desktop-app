#pragma once

#include "rmt/app/orchestrator.hpp"

#include <array>
#include <cstdint>
#include <string>

namespace rdp::app {

class StartupMenu {
public:
    explicit StartupMenu(Orchestrator& orchestrator);

    // Отрисовывает окно выбора режима (Хост / Клиент), список машин в LAN и форму входа
    void Render(bool* open_settings_modal);

    // Предзаполнение полей (например, из аргументов командной строки)
    void SetTargetIp(std::string_view ip);
    void SetPort(std::uint16_t port);
    void SetPassword(std::string_view password);

private:
    void OnConnectClicked();
    void OnStartHostClicked();

    Orchestrator& orchestrator_;

    std::array<char, 64> ip_buffer_{};
    std::array<char, 128> client_password_buffer_{};
    std::array<char, 128> host_password_buffer_{};
    int port_input_ = 3390;

    std::string last_error_msg_;
    bool discovery_started_ = false;
};

} // namespace rdp::app
