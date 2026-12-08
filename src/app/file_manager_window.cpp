#include "rmt/app/file_manager_window.hpp"
#include "rmt/common/app_context.hpp"

#include <algorithm>
#include <cstring>
#include <format>
#include <imgui.h>

namespace rdp::app {

namespace {

std::string FormatByteSize(std::uint64_t bytes) {
    if (bytes < 1024) {
        return std::format("{} Б", bytes);
    }
    const double kb = static_cast<double>(bytes) / 1024.0;
    if (kb < 1024.0) {
        return std::format("{:.1f} КБ", kb);
    }
    const double mb = kb / 1024.0;
    if (mb < 1024.0) {
        return std::format("{:.2f} МБ", mb);
    }
    const double gb = mb / 1024.0;
    return std::format("{:.2f} ГБ", gb);
}

const char* TransferStateToLabel(fs::TransferState st) noexcept {
    switch (st) {
        case fs::TransferState::Queued:     return "В очереди";
        case fs::TransferState::InProgress: return "Передача";
        case fs::TransferState::Paused:     return "Пауза";
        case fs::TransferState::Verifying:  return "Проверка SHA-256";
        case fs::TransferState::Completed:  return "Завершено";
        case fs::TransferState::Failed:     return "Ошибка";
        case fs::TransferState::Cancelled:  return "Отменено";
    }
    return "Неизвестно";
}

} // namespace

FileManagerWindow::FileManagerWindow(Orchestrator& orchestrator)
    : orchestrator_(orchestrator) {
    const auto cfg = common::AppContext::Instance().GetConfig();
    std::error_code ec;
    if (std::filesystem::exists(cfg.default_download_dir, ec)) {
        NavigateLocal(cfg.default_download_dir);
    } else {
        NavigateLocal(std::filesystem::current_path(ec));
    }

    std::strncpy(remote_path_input_.data(), "C:\\", remote_path_input_.size() - 1);
}

void FileManagerWindow::RefreshLocalDirectory() {
    local_selected_idx_ = -1;
    auto res = fs::HostFsProvider::ListDirectory(local_current_path_);
    if (res) {
        local_entries_ = std::move(*res);
        status_error_.clear();
    } else {
        status_error_ = res.error();
    }
}

void FileManagerWindow::NavigateLocal(const std::filesystem::path& new_path) {
    std::error_code ec;
    if (std::filesystem::exists(new_path, ec) && std::filesystem::is_directory(new_path, ec)) {
        local_current_path_ = std::filesystem::canonical(new_path, ec);
        if (ec) {
            local_current_path_ = new_path;
        }
        local_path_input_.fill('\0');
        const std::string p_str = local_current_path_.string();
        std::strncpy(local_path_input_.data(), p_str.c_str(), std::min(p_str.size(), local_path_input_.size() - 1));
        RefreshLocalDirectory();
    }
}

void FileManagerWindow::NavigateRemote(std::string_view new_path) {
    remote_selected_idx_ = -1;
    remote_path_input_.fill('\0');
    std::strncpy(remote_path_input_.data(), new_path.data(), std::min(new_path.size(), remote_path_input_.size() - 1));
    orchestrator_.RequestRemoteDirectory(new_path);
}

void FileManagerWindow::RenderDualPane(bool* is_open) {
    if (is_open == nullptr || !*is_open) {
        return;
    }

    if (!initial_remote_requested_ && orchestrator_.GetState() == SessionState::Connected) {
        NavigateRemote(orchestrator_.GetCachedRemotePath());
        initial_remote_requested_ = true;
    }

    ImGui::SetNextWindowSize(ImVec2(980.0f, 620.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Файловый менеджер", is_open)) {
        ImGui::End();
        return;
    }

    const float total_width = ImGui::GetContentRegionAvail().x;
    const float pane_width = (total_width - 12.0f) * 0.5f;
    const float pane_height = ImGui::GetContentRegionAvail().y - 175.0f;

    // --- ЛЕВАЯ ПАНЕЛЬ: Локальный компьютер (Клиент) ---
    ImGui::BeginChild("LocalPane", ImVec2(pane_width, pane_height), true);
    ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.5f, 1.0f), "Локальный ПК (Клиент)");

    if (ImGui::Button("Вверх##LocUp")) {
        if (local_current_path_.has_parent_path()) {
            NavigateLocal(local_current_path_.parent_path());
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Обновить##LocRef")) {
        RefreshLocalDirectory();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputText("##LocalPath", local_path_input_.data(), local_path_input_.size(), ImGuiInputTextFlags_EnterReturnsTrue)) {
        NavigateLocal(local_path_input_.data());
    }

    if (ImGui::BeginTable("LocalFilesTable", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY, ImVec2(0.0f, pane_height - 95.0f))) {
        ImGui::TableSetupColumn("Имя");
        ImGui::TableSetupColumn("Размер", ImGuiTableColumnFlags_WidthFixed, 95.0f);
        ImGui::TableHeadersRow();

        for (int i = 0; i < static_cast<int>(local_entries_.size()); ++i) {
            const auto& entry = local_entries_[static_cast<std::size_t>(i)];
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);

            const std::string label = entry.is_directory ? ("[Папка] " + entry.name) : entry.name;
            const bool is_selected = (local_selected_idx_ == i);
            if (ImGui::Selectable(label.c_str(), is_selected, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) {
                local_selected_idx_ = i;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && entry.is_directory) {
                    NavigateLocal(local_current_path_ / entry.name);
                }
            }

            ImGui::TableSetColumnIndex(1);
            if (entry.is_directory) {
                ImGui::TextDisabled("<DIR>");
            } else {
                ImGui::TextUnformatted(FormatByteSize(entry.size_bytes).c_str());
            }
        }
        ImGui::EndTable();
    }

    const bool can_upload = (local_selected_idx_ >= 0 &&
                             local_selected_idx_ < static_cast<int>(local_entries_.size()) &&
                             !local_entries_[static_cast<std::size_t>(local_selected_idx_)].is_directory);
    ImGui::BeginDisabled(!can_upload);
    if (ImGui::Button("Отправить на хост ->", ImVec2(-1.0f, 0.0f))) {
        const auto& file_entry = local_entries_[static_cast<std::size_t>(local_selected_idx_)];
        const std::filesystem::path src = local_current_path_ / file_entry.name;
        std::string dst_remote = orchestrator_.GetCachedRemotePath();
        if (!dst_remote.empty() && dst_remote.back() != '\\' && dst_remote.back() != '/') {
            dst_remote += '\\';
        }
        dst_remote += file_entry.name;

        if (auto* engine = orchestrator_.GetTransferEngine()) {
            if (auto res = engine->EnqueueUpload(src, dst_remote); !res) {
                status_error_ = res.error();
            } else {
                status_error_.clear();
            }
        }
    }
    ImGui::EndDisabled();
    ImGui::EndChild();

    ImGui::SameLine();

    // --- ПРАВАЯ ПАНЕЛЬ: Удалённый компьютер (Хост) ---
    ImGui::BeginChild("RemotePane", ImVec2(pane_width, pane_height), true);
    ImGui::TextColored(ImVec4(0.4f, 0.8f, 1.0f, 1.0f), "Удалённый ПК (Хост)");

    if (ImGui::Button("Вверх##RemUp")) {
        std::filesystem::path p(orchestrator_.GetCachedRemotePath());
        if (p.has_parent_path() && p != p.root_path()) {
            NavigateRemote(p.parent_path().string());
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Обновить##RemRef")) {
        NavigateRemote(orchestrator_.GetCachedRemotePath());
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputText("##RemotePath", remote_path_input_.data(), remote_path_input_.size(), ImGuiInputTextFlags_EnterReturnsTrue)) {
        NavigateRemote(remote_path_input_.data());
    }

    const auto remote_entries = orchestrator_.GetCachedRemoteEntries();
    if (ImGui::BeginTable("RemoteFilesTable", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY, ImVec2(0.0f, pane_height - 95.0f))) {
        ImGui::TableSetupColumn("Имя");
        ImGui::TableSetupColumn("Размер", ImGuiTableColumnFlags_WidthFixed, 95.0f);
        ImGui::TableHeadersRow();

        for (int i = 0; i < static_cast<int>(remote_entries.size()); ++i) {
            const auto& entry = remote_entries[static_cast<std::size_t>(i)];
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);

            const std::string label = entry.is_directory ? ("[Папка] " + entry.name) : entry.name;
            const bool is_selected = (remote_selected_idx_ == i);
            if (ImGui::Selectable(label.c_str(), is_selected, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) {
                remote_selected_idx_ = i;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && entry.is_directory) {
                    std::filesystem::path next_p = std::filesystem::path(orchestrator_.GetCachedRemotePath()) / entry.name;
                    NavigateRemote(next_p.string());
                }
            }

            ImGui::TableSetColumnIndex(1);
            if (entry.is_directory) {
                ImGui::TextDisabled("<DIR>");
            } else {
                ImGui::TextUnformatted(FormatByteSize(entry.size_bytes).c_str());
            }
        }
        ImGui::EndTable();
    }

    ImGui::TextDisabled("Для скачивания используйте отправку со стороны хоста или перетаскивание.");
    ImGui::EndChild();

    // --- НИЖНЯЯ ПАНЕЛЬ: Очередь передачи и прогресс-бары ---
    ImGui::Spacing();
    RenderTransferQueue();

    if (!status_error_.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "%s", status_error_.c_str());
    }

    ImGui::End();
}

void FileManagerWindow::RenderTransferQueue() {
    ImGui::BeginChild("TransferQueueChild", ImVec2(0.0f, 130.0f), true);
    ImGui::Text("Очередь передачи файлов:");
    ImGui::SameLine(ImGui::GetWindowWidth() - 165.0f);
    if (ImGui::SmallButton("Очистить завершённые")) {
        if (auto* engine = orchestrator_.GetTransferEngine()) {
            engine->ClearFinished();
        }
    }

    auto* engine = orchestrator_.GetTransferEngine();
    if (engine == nullptr) {
        ImGui::TextDisabled("Движок передачи файлов не активен.");
        ImGui::EndChild();
        return;
    }

    const auto tasks = engine->GetAllTasks();
    if (tasks.empty()) {
        ImGui::TextDisabled("Нет активных задач передачи.");
    } else if (ImGui::BeginTable("TransfersTable", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("Файл");
        ImGui::TableSetupColumn("Прогресс", ImGuiTableColumnFlags_WidthFixed, 180.0f);
        ImGui::TableSetupColumn("Статус / Скорость", ImGuiTableColumnFlags_WidthFixed, 180.0f);
        ImGui::TableSetupColumn("Действия", ImGuiTableColumnFlags_WidthFixed, 120.0f);
        ImGui::TableHeadersRow();

        for (const auto& t : tasks) {
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(t.transfer_id));

            ImGui::TableSetColumnIndex(0);
            const char* dir_prefix = (t.direction == fs::TransferDirection::Upload) ? "[->] " : "[<-] ";
            ImGui::Text("%s%s", dir_prefix, t.local_path.filename().string().c_str());

            ImGui::TableSetColumnIndex(1);
            ImGui::ProgressBar(t.ProgressRatio(), ImVec2(-1.0f, 0.0f));

            ImGui::TableSetColumnIndex(2);
            if (t.state == fs::TransferState::InProgress && t.speed_bytes_per_sec > 0.0) {
                ImGui::Text("%s/с", FormatByteSize(static_cast<std::uint64_t>(t.speed_bytes_per_sec)).c_str());
            } else {
                ImGui::TextUnformatted(TransferStateToLabel(t.state));
            }

            ImGui::TableSetColumnIndex(3);
            if (t.state == fs::TransferState::InProgress || t.state == fs::TransferState::Queued) {
                if (ImGui::SmallButton("Пауза")) engine->PauseTransfer(t.transfer_id);
                ImGui::SameLine();
                if (ImGui::SmallButton("X")) engine->CancelTransfer(t.transfer_id);
            } else if (t.state == fs::TransferState::Paused) {
                if (ImGui::SmallButton("Пуск")) engine->ResumeTransfer(t.transfer_id);
                ImGui::SameLine();
                if (ImGui::SmallButton("X")) engine->CancelTransfer(t.transfer_id);
            }

            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    ImGui::EndChild();
}

} // namespace rdp::app
