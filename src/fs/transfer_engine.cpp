#include "rmt/fs/transfer_engine.hpp"

#include <cstring>
#include <format>

namespace rdp::fs {

namespace {

constexpr std::size_t kFileChunkSize = 65536; // 64 КБ на один сетевой фрейм

template <typename T>
void AppendPod(std::vector<std::uint8_t>& buf, const T& val) {
    const std::size_t offset = buf.size();
    buf.resize(offset + sizeof(T));
    std::memcpy(buf.data() + offset, &val, sizeof(T));
}

template <typename T>
bool ReadPod(std::span<const std::uint8_t>& view, T& out) {
    if (view.size() < sizeof(T)) {
        return false;
    }
    std::memcpy(&out, view.data(), sizeof(T));
    view = view.subspan(sizeof(T));
    return true;
}

} // namespace

TransferEngine::TransferEngine(SendPacketCallback send_callback)
    : send_callback_(std::move(send_callback)) {}

TransferEngine::~TransferEngine() {
    std::scoped_lock lock(mutex_);
    for (auto& [id, task] : tasks_) {
        if (task.in_stream.is_open()) task.in_stream.close();
        if (task.out_stream.is_open()) task.out_stream.close();
    }
}

std::expected<std::uint64_t, std::string> TransferEngine::EnqueueUpload(
    const std::filesystem::path& local_file,
    std::string remote_target_path
) {
    std::error_code ec;
    if (!std::filesystem::exists(local_file, ec) || std::filesystem::is_directory(local_file, ec)) {
        return std::unexpected(std::format("Локальный файл не найден: {}", local_file.string()));
    }

    const std::uint64_t file_size = std::filesystem::file_size(local_file, ec);
    if (ec) {
        return std::unexpected(std::format("Ошибка получения размера файла: {}", ec.message()));
    }

    auto sha_res = IntegrityVerifier::ComputeFileSha256(local_file);
    if (!sha_res) {
        return std::unexpected(sha_res.error());
    }

    const std::uint64_t id = next_id_.fetch_add(1, std::memory_order_relaxed);

    ActiveTask task{};
    task.info.transfer_id = id;
    task.info.direction = TransferDirection::Upload;
    task.info.state = TransferState::Queued;
    task.info.local_path = local_file;
    task.info.remote_path = std::move(remote_target_path);
    task.info.total_bytes = file_size;
    task.expected_sha256 = *sha_res;
    task.last_speed_sample = std::chrono::steady_clock::now();

    task.in_stream.open(local_file, std::ios::binary);
    if (!task.in_stream.is_open()) {
        return std::unexpected(std::format("Не удалось открыть файл на чтение: {}", local_file.string()));
    }

    {
        std::scoped_lock lock(mutex_);
        tasks_.emplace(id, std::move(task));
        upload_queue_.push_back(id);
    }

    return id;
}

std::expected<std::uint64_t, std::string> TransferEngine::RegisterIncomingTransfer(
    std::uint64_t transfer_id,
    const std::filesystem::path& local_dest_path,
    std::string remote_source_path,
    std::uint64_t total_bytes
) {
    std::error_code ec;
    if (local_dest_path.has_parent_path()) {
        std::filesystem::create_directories(local_dest_path.parent_path(), ec);
    }

    ActiveTask task{};
    task.info.transfer_id = transfer_id;
    task.info.direction = TransferDirection::Download;
    task.info.state = TransferState::InProgress;
    task.info.local_path = local_dest_path;
    task.info.remote_path = std::move(remote_source_path);
    task.info.total_bytes = total_bytes;
    task.last_speed_sample = std::chrono::steady_clock::now();

    task.out_stream.open(local_dest_path, std::ios::binary | std::ios::trunc);
    if (!task.out_stream.is_open()) {
        return std::unexpected(std::format("Не удалось создать файл для записи: {}", local_dest_path.string()));
    }

    std::scoped_lock lock(mutex_);
    tasks_[transfer_id] = std::move(task);
    return transfer_id;
}

bool TransferEngine::ProcessNextChunk() {
    std::vector<std::uint8_t> packet_to_send;

    {
        std::scoped_lock lock(mutex_);
        while (!upload_queue_.empty()) {
            const std::uint64_t id = upload_queue_.front();
            auto it = tasks_.find(id);
            if (it == tasks_.end()) {
                upload_queue_.pop_front();
                continue;
            }

            ActiveTask& task = it->second;
            if (task.info.state == TransferState::Cancelled ||
                task.info.state == TransferState::Completed ||
                task.info.state == TransferState::Failed) {
                upload_queue_.pop_front();
                continue;
            }

            if (task.info.state == TransferState::Paused) {
                // Перемещаем приостановленную задачу в конец очереди, чтобы не блокировать остальные
                upload_queue_.pop_front();
                upload_queue_.push_back(id);
                return false;
            }

            task.info.state = TransferState::InProgress;

            // Шаг 1: Отправка заголовка инициализации передачи (TransferInit)
            if (!task.header_sent) {
                packet_to_send.reserve(1 + 8 + 8 + 2 + task.info.remote_path.size());
                packet_to_send.push_back(static_cast<std::uint8_t>(FsPacketType::TransferInit));
                AppendPod(packet_to_send, task.info.transfer_id);
                AppendPod(packet_to_send, task.info.total_bytes);

                const std::uint16_t path_len = static_cast<std::uint16_t>(task.info.remote_path.size());
                AppendPod(packet_to_send, path_len);
                packet_to_send.insert(
                    packet_to_send.end(),
                    task.info.remote_path.begin(),
                    task.info.remote_path.end()
                );

                task.header_sent = true;
                break;
            }

            // Шаг 2: Чтение и отправка очередного блока данных (TransferChunk)
            if (task.info.transferred_bytes < task.info.total_bytes) {
                std::vector<std::uint8_t> chunk(kFileChunkSize);
                task.in_stream.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(kFileChunkSize));
                const std::streamsize read_bytes = task.in_stream.gcount();

                if (read_bytes <= 0) {
                    task.info.state = TransferState::Failed;
                    task.info.error_message = "Неожиданный конец файла при чтении.";
                    task.in_stream.close();
                    upload_queue_.pop_front();
                    return false;
                }

                const std::uint32_t chunk_len = static_cast<std::uint32_t>(read_bytes);
                packet_to_send.reserve(1 + 8 + 8 + 4 + chunk_len);
                packet_to_send.push_back(static_cast<std::uint8_t>(FsPacketType::TransferChunk));
                AppendPod(packet_to_send, task.info.transfer_id);
                AppendPod(packet_to_send, task.info.transferred_bytes);
                AppendPod(packet_to_send, chunk_len);
                packet_to_send.insert(
                    packet_to_send.end(),
                    chunk.begin(),
                    chunk.begin() + static_cast<std::ptrdiff_t>(chunk_len)
                );

                task.info.transferred_bytes += chunk_len;
                UpdateSpeed(task, chunk_len);
                break;
            }

            // Шаг 3: Все байты отправлены — посылаем финализирующий пакет с SHA-256 (TransferComplete)
            packet_to_send.reserve(1 + 8 + kSha256DigestSize);
            packet_to_send.push_back(static_cast<std::uint8_t>(FsPacketType::TransferComplete));
            AppendPod(packet_to_send, task.info.transfer_id);
            packet_to_send.insert(
                packet_to_send.end(),
                task.expected_sha256.begin(),
                task.expected_sha256.end()
            );

            task.in_stream.close();
            task.info.state = TransferState::Verifying;
            task.info.speed_bytes_per_sec = 0.0;
            upload_queue_.pop_front();
            break;
        }
    }

    if (!packet_to_send.empty() && send_callback_) {
        send_callback_(std::move(packet_to_send));
        return true;
    }

    return false;
}

std::expected<void, std::string> TransferEngine::HandleIncomingPacket(std::span<const std::uint8_t> packet) {
    if (packet.empty()) {
        return std::unexpected("Пустой пакет в файловом канале.");
    }

    const auto type = static_cast<FsPacketType>(packet[0]);
    std::span<const std::uint8_t> view = packet.subspan(1);

    switch (type) {
        case FsPacketType::TransferInit: {
            std::uint64_t transfer_id = 0;
            std::uint64_t total_bytes = 0;
            std::uint16_t path_len = 0;

            if (!ReadPod(view, transfer_id) || !ReadPod(view, total_bytes) || !ReadPod(view, path_len) ||
                view.size() < path_len) {
                return std::unexpected("Повреждённый пакет TransferInit.");
            }

            std::string dest_path(reinterpret_cast<const char*>(view.data()), path_len);
            auto reg = RegisterIncomingTransfer(transfer_id, dest_path, dest_path, total_bytes);
            if (!reg) {
                SendCancelNotification(transfer_id);
                return std::unexpected(reg.error());
            }
            return {};
        }

        case FsPacketType::TransferChunk: {
            std::uint64_t transfer_id = 0;
            std::uint64_t offset = 0;
            std::uint32_t chunk_len = 0;

            if (!ReadPod(view, transfer_id) || !ReadPod(view, offset) || !ReadPod(view, chunk_len) ||
                view.size() < chunk_len) {
                return std::unexpected("Повреждённый пакет TransferChunk.");
            }

            std::scoped_lock lock(mutex_);
            auto it = tasks_.find(transfer_id);
            if (it == tasks_.end()) {
                return std::unexpected(std::format("Неизвестный ID передачи: {}", transfer_id));
            }

            ActiveTask& task = it->second;
            if (task.info.state == TransferState::Cancelled) {
                return {};
            }

            task.out_stream.seekp(static_cast<std::streamoff>(offset));
            task.out_stream.write(reinterpret_cast<const char*>(view.data()), chunk_len);
            if (!task.out_stream) {
                task.info.state = TransferState::Failed;
                task.info.error_message = "Ошибка записи блока на диск.";
                task.out_stream.close();
                return std::unexpected(task.info.error_message);
            }

            task.info.transferred_bytes += chunk_len;
            UpdateSpeed(task, chunk_len);
            return {};
        }

        case FsPacketType::TransferComplete: {
            std::uint64_t transfer_id = 0;
            if (!ReadPod(view, transfer_id) || view.size() < kSha256DigestSize) {
                return std::unexpected("Повреждённый пакет TransferComplete.");
            }

            Sha256Digest expected_hash{};
            std::memcpy(expected_hash.data(), view.data(), kSha256DigestSize);

            std::filesystem::path saved_path;
            {
                std::scoped_lock lock(mutex_);
                auto it = tasks_.find(transfer_id);
                if (it == tasks_.end()) {
                    return std::unexpected(std::format("Неизвестный ID передачи при завершении: {}", transfer_id));
                }
                it->second.out_stream.flush();
                it->second.out_stream.close();
                it->second.info.state = TransferState::Verifying;
                saved_path = it->second.info.local_path;
            }

            // Сверяем SHA-256 принятого файла
            auto verify_res = IntegrityVerifier::VerifyFileChecksum(saved_path, expected_hash);
            const bool is_valid = verify_res.has_value() && *verify_res;

            {
                std::scoped_lock lock(mutex_);
                auto it = tasks_.find(transfer_id);
                if (it != tasks_.end()) {
                    it->second.info.speed_bytes_per_sec = 0.0;
                    if (is_valid) {
                        it->second.info.state = TransferState::Completed;
                    } else {
                        it->second.info.state = TransferState::Failed;
                        it->second.info.error_message = verify_res
                            ? "Контрольная сумма SHA-256 не совпала!"
                            : verify_res.error();
                    }
                }
            }

            // Отправляем подтверждение отправителю (TransferAck)
            std::vector<std::uint8_t> ack;
            ack.reserve(1 + 8 + 1);
            ack.push_back(static_cast<std::uint8_t>(FsPacketType::TransferAck));
            AppendPod(ack, transfer_id);
            ack.push_back(is_valid ? 1 : 0);
            if (send_callback_) {
                send_callback_(std::move(ack));
            }
            return {};
        }

        case FsPacketType::TransferAck: {
            std::uint64_t transfer_id = 0;
            if (!ReadPod(view, transfer_id) || view.empty()) {
                return std::unexpected("Повреждённый пакет TransferAck.");
            }

            const bool success = (view[0] != 0);
            std::scoped_lock lock(mutex_);
            auto it = tasks_.find(transfer_id);
            if (it != tasks_.end()) {
                if (success) {
                    it->second.info.state = TransferState::Completed;
                } else {
                    it->second.info.state = TransferState::Failed;
                    it->second.info.error_message = "Получатель отклонил файл (ошибка SHA-256).";
                }
            }
            return {};
        }

        case FsPacketType::TransferCancel: {
            std::uint64_t transfer_id = 0;
            if (!ReadPod(view, transfer_id)) {
                return std::unexpected("Повреждённый пакет TransferCancel.");
            }

            std::scoped_lock lock(mutex_);
            auto it = tasks_.find(transfer_id);
            if (it != tasks_.end()) {
                if (it->second.in_stream.is_open()) it->second.in_stream.close();
                if (it->second.out_stream.is_open()) it->second.out_stream.close();
                it->second.info.state = TransferState::Cancelled;
                it->second.info.speed_bytes_per_sec = 0.0;
            }
            return {};
        }

        default:
            return {};
    }
}

void TransferEngine::PauseTransfer(std::uint64_t transfer_id) {
    std::scoped_lock lock(mutex_);
    auto it = tasks_.find(transfer_id);
    if (it != tasks_.end() &&
        (it->second.info.state == TransferState::InProgress || it->second.info.state == TransferState::Queued)) {
        it->second.info.state = TransferState::Paused;
        it->second.info.speed_bytes_per_sec = 0.0;
    }
}

void TransferEngine::ResumeTransfer(std::uint64_t transfer_id) {
    std::scoped_lock lock(mutex_);
    auto it = tasks_.find(transfer_id);
    if (it != tasks_.end() && it->second.info.state == TransferState::Paused) {
        it->second.info.state = TransferState::Queued;
        it->second.last_speed_sample = std::chrono::steady_clock::now();
        it->second.bytes_since_sample = 0;
    }
}

void TransferEngine::CancelTransfer(std::uint64_t transfer_id) {
    bool should_notify = false;
    {
        std::scoped_lock lock(mutex_);
        auto it = tasks_.find(transfer_id);
        if (it != tasks_.end() &&
            it->second.info.state != TransferState::Completed &&
            it->second.info.state != TransferState::Cancelled) {
            if (it->second.in_stream.is_open()) it->second.in_stream.close();
            if (it->second.out_stream.is_open()) it->second.out_stream.close();
            it->second.info.state = TransferState::Cancelled;
            it->second.info.speed_bytes_per_sec = 0.0;
            should_notify = true;
        }
    }

    if (should_notify) {
        SendCancelNotification(transfer_id);
    }
}

void TransferEngine::ClearFinished() {
    std::scoped_lock lock(mutex_);
    std::erase_if(tasks_, [](const auto& pair) {
        const auto st = pair.second.info.state;
        return st == TransferState::Completed || st == TransferState::Failed || st == TransferState::Cancelled;
    });
}

std::vector<TransferTaskInfo> TransferEngine::GetAllTasks() const {
    std::scoped_lock lock(mutex_);
    std::vector<TransferTaskInfo> result;
    result.reserve(tasks_.size());
    for (const auto& [id, task] : tasks_) {
        result.push_back(task.info);
    }
    return result;
}

void TransferEngine::UpdateSpeed(ActiveTask& task, std::uint64_t newly_transferred) {
    task.bytes_since_sample += newly_transferred;
    const auto now = std::chrono::steady_clock::now();
    const double elapsed_sec = std::chrono::duration<double>(now - task.last_speed_sample).count();

    if (elapsed_sec >= 0.5) {
        task.info.speed_bytes_per_sec = static_cast<double>(task.bytes_since_sample) / elapsed_sec;
        task.bytes_since_sample = 0;
        task.last_speed_sample = now;
    }
}

void TransferEngine::SendCancelNotification(std::uint64_t transfer_id) {
    if (!send_callback_) {
        return;
    }
    std::vector<std::uint8_t> pkt;
    pkt.reserve(1 + 8);
    pkt.push_back(static_cast<std::uint8_t>(FsPacketType::TransferCancel));
    AppendPod(pkt, transfer_id);
    send_callback_(std::move(pkt));
}

} // namespace rdp::fs
