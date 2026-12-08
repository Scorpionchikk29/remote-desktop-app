#pragma once

#include "rmt/shell/conpty_session.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace rdp::shell {

class StreamWorker {
public:
    using OutputChunkCallback = std::function<void(std::span<const std::uint8_t>)>;
    using SessionClosedCallback = std::function<void(std::string_view reason)>;

    explicit StreamWorker(ConPtySession& session);
    ~StreamWorker();

    StreamWorker(const StreamWorker&) = delete;
    StreamWorker& operator=(const StreamWorker&) = delete;

    // Запускает фоновый поток чтения из канала ConPTY
    [[nodiscard]] std::expected<void, std::string> StartReading(
        OutputChunkCallback on_output,
        SessionClosedCallback on_closed = nullptr
    );

    // Останавливает поток чтения
    void StopReading();

    // Принудительно сбрасывает накопленный буфер в коллбэк отправки
    void FlushBuffer();

    [[nodiscard]] bool IsReading() const noexcept {
        return reading_.load(std::memory_order_acquire);
    }

private:
    void ReadLoop(std::stop_token stop_token);

    ConPtySession& session_;
    OutputChunkCallback on_output_;
    SessionClosedCallback on_closed_;

    std::jthread worker_thread_;
    std::atomic<bool> reading_{false};

    std::mutex buffer_mutex_;
    std::vector<std::uint8_t> pending_buffer_;
};

} // namespace rdp::shell
