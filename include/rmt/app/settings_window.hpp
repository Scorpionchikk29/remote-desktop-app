#pragma once

#include "rmt/common/app_context.hpp"

#include <array>
#include <filesystem>

namespace rdp::app {

class SettingsWindow {
public:
    explicit SettingsWindow(std::filesystem::path config_file_path = "config.json");

    // Загружает текущие параметры из AppContext в локальный буфер редактирования
    void SyncFromContext();

    // Отрисовывает модальное окно настроек, если *is_open == true
    void RenderSettingsModal(bool* is_open);

private:
    void ApplyChanges();

    std::filesystem::path config_file_path_;
    common::AppConfig draft_config_{};
    int port_edit_ = 3390;
    int fps_edit_ = 60;
    int quality_edit_ = 80;
    std::array<char, 260> download_dir_buf_{};
    std::string status_feedback_;
};

} // namespace rdp::app
