#include "rmt/app/settings_window.hpp"

#include <algorithm>
#include <cstring>
#include <imgui.h>

namespace rdp::app {

SettingsWindow::SettingsWindow(std::filesystem::path config_file_path)
    : config_file_path_(std::move(config_file_path)) {
    SyncFromContext();
}

void SettingsWindow::SyncFromContext() {
    draft_config_ = common::AppContext::Instance().GetConfig();
    port_edit_ = static_cast<int>(draft_config_.port);
    fps_edit_ = static_cast<int>(draft_config_.target_fps);
    quality_edit_ = static_cast<int>(draft_config_.compression_quality);

    download_dir_buf_.fill('\0');
    const std::string dir_str = draft_config_.default_download_dir.string();
    std::strncpy(download_dir_buf_.data(), dir_str.c_str(), std::min(dir_str.size(), download_dir_buf_.size() - 1));
    status_feedback_.clear();
}

void SettingsWindow::RenderSettingsModal(bool* is_open) {
    if (is_open == nullptr || !*is_open) {
        return;
    }

    ImGui::OpenPopup("Настройки приложения");

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(500.0f, 360.0f), ImGuiCond_FirstUseEver);

    if (ImGui::BeginPopupModal("Настройки приложения", is_open, ImGuiWindowFlags_NoResize)) {
        if (ImGui::BeginTabBar("SettingsTabs")) {
            if (ImGui::BeginTabItem("Видео и сеть")) {
                ImGui::Spacing();
                ImGui::SliderInt("Целевой FPS", &fps_edit_, 15, 120);
                ImGui::SliderInt("Качество сжатия (%)", &quality_edit_, 10, 100);
                ImGui::InputInt("Порт по умолчанию", &port_edit_);
                port_edit_ = std::clamp(port_edit_, 1, 65535);
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Звук и буфер обмена")) {
                ImGui::Spacing();
                ImGui::Checkbox("Передавать системный звук (WASAPI + Opus)", &draft_config_.enable_audio);
                ImGui::Checkbox("Синхронизировать буфер обмена", &draft_config_.enable_clipboard_sync);
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Файлы")) {
                ImGui::Spacing();
                ImGui::Text("Папка для сохранения загрузок:");
                ImGui::InputText("##DownloadDir", download_dir_buf_.data(), download_dir_buf_.size());
                ImGui::EndTabItem();
            }

            ImGui::EndTabBar();
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (ImGui::Button("Сохранить", ImVec2(120.0f, 0.0f))) {
            ApplyChanges();
        }
        ImGui::SameLine();
        if (ImGui::Button("Закрыть", ImVec2(120.0f, 0.0f))) {
            *is_open = false;
            ImGui::CloseCurrentPopup();
        }

        if (!status_feedback_.empty()) {
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.4f, 1.0f), "%s", status_feedback_.c_str());
        }

        ImGui::EndPopup();
    }
}

void SettingsWindow::ApplyChanges() {
    draft_config_.port = static_cast<std::uint16_t>(port_edit_);
    draft_config_.target_fps = static_cast<std::uint32_t>(fps_edit_);
    draft_config_.compression_quality = static_cast<std::uint8_t>(quality_edit_);
    draft_config_.default_download_dir = std::filesystem::path(download_dir_buf_.data());

    common::AppContext::Instance().UpdateConfig(draft_config_);
    if (auto res = common::AppContext::Instance().SaveConfig(config_file_path_); !res) {
        status_feedback_ = "Применено в памяти, но ошибка сохранения: " + res.error();
    } else {
        status_feedback_ = "Настройки успешно сохранены.";
    }
}

} // namespace rdp::app
