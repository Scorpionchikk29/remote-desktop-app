#include "rmt/shell/stream_worker.hpp"

#include <array>

namespace rdp::shell {

namespace {
constexpr std::size_t kReadChunkSize = 4096;
constexpr std::size_t kMaxCoalesceBytes = 8192;
} // namespace

StreamWorker::StreamWorker(ConPtySession& session)
    : session_(session) {
    pending_buffer_.reserve(kMaxCoalesceBytes);
}

StreamWorker::~StreamWorker() {
    StopReading();
}

std::expected<void, std::string> StreamWorker::StartReading(
    OutputChunkCallback on_output,
    SessionClosedCallback on_closed
) {
    if (reading_.load(std::memory_order_acquire)) {
        return std::unexpected("StreamWorker уже запущен.");
    }

    if (!on_output) {
        return std::unexpected("Не задан обработчик выходного потока (on_output).");
    }

    on_output_ = std::move(on_output);
    on_closed_ = std::move(on_closed);
    reading_.store(true, std::memory_order_release);

    worker_thread_ = std::jthread([this](std::stop_token st) {
        ReadLoop(st);
    });

    return {};
}

void StreamWorker::StopReading() {
    if (!reading_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    worker_thread_.request_stop();

    // Закрытие ConPTY разблокирует ожидающий вызов ReadFile в рабочем потоке
    session_.Terminate();

    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }

    FlushBuffer();
}

void StreamWorker::FlushBuffer() {
    std::vector<std::uint8_t> chunk_to_send;
    {
        std::scoped_lock lock(buffer_mutex_);
        if (pending_buffer_.empty()) {
            return;
        }
        chunk_to_send.swap(pending_buffer_);
        pending_buffer_.reserve(kMaxCoalesceBytes);
    }

    if (on_output_ && !chunk_to_send.empty()) {
        on_output_(chunk_to_send);
    }
}

void StreamWorker::ReadLoop(std::stop_token stop_token) {
    std::array<std::uint8_t, kReadChunkSize> read_buf{};
    std::string close_reason = "Сессия терминала завершена";

    while (!stop_token.stop_requested() && reading_.load(std::memory_order_acquire)) {
        auto read_res = session_.ReadOutput(read_buf);
        if (!read_res) {
            close_reason = read_res.error();
            break;
        }

        const std::size_t bytes_read = *read_res;
        if (bytes_read == 0) {
            // Канал закрыт (ERROR_BROKEN_PIPE) — процесс оболочки завершился штатно
            close_reason = "Процесс оболочки завершил работу";
            break;
        }

        bool should_flush = false;
        {
            std::scoped_lock lock(buffer_mutex_);
            pending_buffer_.insert(
                pending_buffer_.end(),
                read_buf.begin(),
                read_buf.begin() + static_cast<std::ptrdiff_t>(bytes_read)
            );
            if (pending_buffer_.size() >= kMaxCoalesceBytes) {
                should_flush = true;
            }
        }

        // Если буфер заполнился или прочитан неполный блок (конец текущей порции вывода), отправляем сразу
        if (should_flush || bytes_read < kReadChunkSize) {
            FlushBuffer();
        }
    }

    FlushBuffer();
    reading_.store(false, std::memory_order_release);

    if (on_closed_ && !stop_token.stop_requested()) {
        on_closed_(close_reason);
    }
}

} // namespace rdp::shell
