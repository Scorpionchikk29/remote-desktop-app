#pragma once

#include "rmt/fs/integrity_verifier.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace rdp::fs {

enum class TransferDirection : std::uint8_t {
    Upload   = 1, // Отправка локального файла удалённой стороне
    Download = 2  // Приём файла от удалённой стороны
};

enum class TransferState : std::uint8_t {
    Queued,
    InProgress,
    Paused,
    Verifying,
    Completed,
    Failed,
    Cancelled
};

enum class FsPacketType : std::uint8_t {
    ListDirRequest   = 1,
    ListDirResponse  = 2,
    TransferInit     = 3,
    TransferChunk    = 4,
    TransferComplete = 5,
    TransferAck      = 6,
    TransferCancel   = 7
};

struct TransferTaskInfo {
    std::uint64_t transfer_id = 0;
    TransferDirection direction = TransferDirection::Upload;
    TransferState state = TransferState::Queued;
    std::filesystem::path local_path;
    std::string remote_path;
    std::uint64_t total_bytes = 0;
    std::uint64_t transferred_bytes = 0;
    double speed_bytes_per_sec = 0.0;
    std::string error_message;

    [[nodiscard]] float ProgressRatio() const noexcept {
        if (total_bytes == 0) return state == TransferState::Completed ? 1.0f : 0.0f;
        return static_cast<float>(static_cast<double>(transferred_bytes) / static_cast<double>(total_bytes));
    }
};

class TransferEngine {
public:
    using SendPacketCallback = std::function<void(std::vector<std::uint8_t>&&)>;

    explicit TransferEngine(SendPacketCallback send_callback);
    ~TransferEngine();

    TransferEngine(const TransferEngine&) = delete;
    TransferEngine& operator=(const TransferEngine&) = delete;

    // Добавляет файл в очередь исходящей отправки
    [[nodiscard]] std::expected<std::uint64_t, std::string> EnqueueUpload(
        const std::filesystem::path& local_file,
        std::string remote_target_path
    );

    // Регистрирует входящую передачу файла (при получении TransferInit или запросе скачивания)
    [[nodiscard]] std::expected<std::uint64_t, std::string> RegisterIncomingTransfer(
        std::uint64_t transfer_id,
        const std::filesystem::path& local_dest_path,
        std::string remote_source_path,
        std::uint64_t total_bytes
    );

    // Обрабатывает отправку очередного блока данных (вызывается в рабочем цикле или по таймеру)
    // Возвращает true, если была выполнена работа (отправлен пакет)
    bool ProcessNextChunk();

    // Обрабатывает входящий пакет файлового канала от удалённой стороны
    [[nodiscard]] std::expected<void, std::string> HandleIncomingPacket(std::span<const std::uint8_t> packet);

    // Управление состоянием задач
    void PauseTransfer(std::uint64_t transfer_id);
    void ResumeTransfer(std::uint64_t transfer_id);
    void CancelTransfer(std::uint64_t transfer_id);
    void ClearFinished();

    // Получение снимка всех задач для отрисовки прогресс-баров в UI
    [[nodiscard]] std::vector<TransferTaskInfo> GetAllTasks() const;

private:
    struct ActiveTask {
        TransferTaskInfo info;
        std::ifstream in_stream;
        std::ofstream out_stream;
        Sha256Digest expected_sha256{};
        bool header_sent = false;
        std::chrono::steady_clock::time_point last_speed_sample{};
        std::uint64_t bytes_since_sample = 0;
    };

    void UpdateSpeed(ActiveTask& task, std::uint64_t newly_transferred);
    void SendCancelNotification(std::uint64_t transfer_id);

    SendPacketCallback send_callback_;
    mutable std::mutex mutex_;
    std::atomic<std::uint64_t> next_id_{1};

    std::unordered_map<std::uint64_t, ActiveTask> tasks_;
    std::deque<std::uint64_t> upload_queue_;
};

} // namespace rdp::fs
