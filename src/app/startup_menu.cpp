#include "rmt/app/startup_menu.hpp"
#include "rmt/common/app_context.hpp"

#include <cstring>
#include <format>
#include <imgui.h>

namespace rdp::app {

StartupMenu::StartupMenu(Orchestrator& orchestrator)
    : orchestrator_(orchestrator) {
    const auto cfg = common::AppContext::Instance().GetConfig();
    port_input_ = static_cast<int>(cfg.port);
    std::strncpy(ip_buffer_.data(), "127.0.0.1", ip_buffer_.size() - 1);
}

void StartupMenu::SetTargetIp(std::string_view ip) {
    ip_buffer_.fill('\0');
    std::strncpy(ip_buffer_.data(), ip.data(), std::min(ip.size(), ip_buffer_.size() - 1));
}

void StartupMenu::SetPort(std::uint16_t port) {
    port_input_ = static_cast<int>(port);
}

void StartupMenu::SetPassword(std::string_view password) {
    client_password_buffer_.fill('\0');
    std::strncpy(client_password_buffer_.data(), password.data(), std::min(password.size(), client_password_buffer_.size() - 1));
    host_password_buffer_.fill('\0');
    std::strncpy(host_password_buffer_.data(), password.data(), std::min(password.size(), host_password_buffer_.size() - 1));
}

void StartupMenu::Render(bool* open_settings_modal) {
    if (!discovery_started_) {
        (void)orchestrator_.StartLanDiscovery(3391);
        discovery_started_ = true;
    }

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(640.0f, 440.0f), ImGuiCond_FirstUseEver);

    constexpr ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoSavedSettings;

    if (!ImGui::Begin("Удалённый рабочий стол — Выбор режима", nullptr, flags)) {
        ImGui::End();
        return;
    }

    const SessionState state = orchestrator_.GetState();
    const bool is_busy = (state == SessionState::Connecting || state == SessionState::HostingWaiting);

    // Верхняя строка статуса и кнопка настроек
    ImGui::TextColored(ImVec4(0.4f, 0.8f, 1.0f, 1.0f), "Статус: %s", orchestrator_.GetStatusMessage().c_str());
    ImGui::SameLine(ImGui::GetWindowWidth() - 120.0f);
    if (ImGui::Button("Настройки...", ImVec2(105.0f, 0.0f))) {
        if (open_settings_modal != nullptr) {
            *open_settings_modal = true;
        }
    }

    ImGui::Separator();
    ImGui::Spacing();

    if (ImGui::BeginTabBar("StartupModeTabs")) {
        // Вкладка 1: Подключение к удалённому компьютеру (Master)
        if (ImGui::BeginTabItem("Подключиться (Клиент)")) {
            ImGui::Spacing();
            ImGui::BeginDisabled(is_busy);

            ImGui::InputText("IP-адрес хоста", ip_buffer_.data(), ip_buffer_.size());
            ImGui::InputInt("Порт", &port_input_);
            port_input_ = std::clamp(port_input_, 1, 65535);
            ImGui::InputText("Пароль доступа", client_password_buffer_.data(), client_password_buffer_.size(), ImGuiInputTextFlags_Password);

            ImGui::Spacing();
            if (ImGui::Button("Подключиться", ImVec2(180.0f, 32.0f))) {
                OnConnectClicked();
            }

            ImGui::EndDisabled();

            if (is_busy) {
                ImGui::SameLine();
                if (ImGui::Button("Отмена", ImVec2(100.0f, 32.0f))) {
                    orchestrator_.Shutdown();
                }
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Text("Обнаруженные хосты в локальной сети (LAN):");

            const auto hosts = orchestrator_.GetDiscoveredHosts();
            if (ImGui::BeginTable("LanHostsTable", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, ImVec2(0.0f, 140.0f))) {
                ImGui::TableSetupColumn("Имя компьютера");
                ImGui::TableSetupColumn("IP-адрес");
                ImGui::TableSetupColumn("Порт", ImGuiTableColumnFlags_WidthFixed, 70.0f);
                ImGui::TableHeadersRow();

                for (const auto& host : hosts) {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    if (ImGui::Selectable(host.hostname.c_str(), false, ImGuiSelectableFlags_SpanAllColumns)) {
                        SetTargetIp(host.ip_address);
                        port_input_ = static_cast<int>(host.tcp_port);
                    }
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextUnformatted(host.ip_address.c_str());
                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%u", host.tcp_port);
                }
                ImGui::EndTable();
            }

            ImGui::EndTabItem();
        }

        // Вкладка 2: Разрешить подключение к этому ПК (Host)
        if (ImGui::BeginTabItem("Разрешить доступ (Хост)")) {
            ImGui::Spacing();
            ImGui::TextWrapped("В этом режиме другие пользователи смогут подключиться к вашему экрану, звуку, терминалу и файловой системе.");
            ImGui::Spacing();

            ImGui::BeginDisabled(is_busy);
            ImGui::InputInt("Порт прослушивания", &port_input_);
            port_input_ = std::clamp(port_input_, 1, 65535);
            ImGui::InputText("Задать пароль сессии", host_password_buffer_.data(), host_password_buffer_.size(), ImGuiInputTextFlags_Password);

            ImGui::Spacing();
            if (ImGui::Button("Запустить сервер", ImVec2(180.0f, 32.0f))) {
                OnStartHostClicked();
            }
            ImGui::EndDisabled();

            if (state == SessionState::HostingWaiting) {
                ImGui::SameLine();
                if (ImGui::Button("Остановить сервер", ImVec2(160.0f, 32.0f))) {
                    orchestrator_.Shutdown();
                }
            }

            ImGui::EndTabItem();
        }

        ImGui::EndTabBar();
    }

    if (!last_error_msg_.empty()) {
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "Ошибка: %s", last_error_msg_.c_str());
    }

    ImGui::End();
}

void StartupMenu::OnConnectClicked() {
    last_error_msg_.clear();
    const std::string_view ip(ip_buffer_.data());
    const std::string_view pwd(client_password_buffer_.data());

    if (ip.empty()) {
        last_error_msg_ = "Укажите IP-адрес хоста.";
        return;
    }
    if (pwd.empty()) {
        last_error_msg_ = "Введите пароль доступа.";
        return;
    }

    if (auto res = orchestrator_.ConnectToPeer(ip, static_cast<std::uint16_t>(port_input_), pwd); !res) {
        last_error_msg_ = res.error();
    }
}

void StartupMenu::OnStartHostClicked() {
    last_error_msg_.clear();
    const std::string_view pwd(host_password_buffer_.data());

    if (pwd.empty()) {
        last_error_msg_ = "Задайте непустой пароль для защиты входящих подключений.";
        return;
    }

    if (auto res = orchestrator_.StartHostMode(static_cast<std::uint16_t>(port_input_), pwd); !res) {
        last_error_msg_ = res.error();
    }
}

} // namespace rdp::app
