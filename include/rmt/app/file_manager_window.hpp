#pragma once

#include "rmt/app/orchestrator.hpp"
#include "rmt/fs/host_fs_provider.hpp"

#include <array>
#include <filesystem>
#include <string>
#include <vector>

namespace rdp::app {

class FileManagerWindow {
public:
    explicit FileManagerWindow(Orchestrator& orchestrator);

    // Отрисовывает двухпанельный файловый менеджер и очередь активных передач
    void RenderDualPane(bool* is_open);

private:
    void RefreshLocalDirectory();
    void NavigateLocal(const std::filesystem::path& new_path);
    void NavigateRemote(std::string_view new_path);
    void RenderTransferQueue();

    Orchestrator& orchestrator_;

    // Локальная панель (Клиент)
    std::filesystem::path local_current_path_;
    std::array<char, 512> local_path_input_{};
    std::vector<fs::FileEntry> local_entries_;
    int local_selected_idx_ = -1;

    // Удалённая панель (Хост)
    std::array<char, 512> remote_path_input_{};
    int remote_selected_idx_ = -1;
    bool initial_remote_requested_ = false;

    std::string status_error_;
};

} // namespace rdp::app
