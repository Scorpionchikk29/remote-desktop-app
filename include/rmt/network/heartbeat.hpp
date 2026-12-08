#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <stop_token>
#include <thread>

namespace rdp::network {
class Multiplexer;

class Heartbeat {
public:
    using SendPingCallback = std::function<void(std::uint64_t timestamp_us)>;
    using TimeoutCallback = std::function<void()>;

    Heartbeat() = default;
    explicit Heartbeat(Multiplexer& mux) noexcept : mux_(&mux) {}
    ~Heartbeat();

    Heartbeat(const Heartbeat&) = delete;
    Heartbeat& operator=(const Heartbeat&) = delete;

    // Запуск фонового контроля активности соединения
    void Start(
        std::chrono::milliseconds interval,
        std::chrono::milliseconds timeout,
        SendPingCallback on_send_ping,
        TimeoutCallback on_timeout
    );

    void Start(TimeoutCallback on_timeout) {
        Start(std::chrono::milliseconds(1000), std::chrono::milliseconds(5000), nullptr, std::move(on_timeout));
    }
    void Stop();

    // Вызывается при получении ответного Pong-пакета с исходной меткой времени
    void OnPongReceived(std::uint64_t echoed_timestamp_us) noexcept;

    // Вызывается при получении любого входящего пакета для сброса таймера простоя
    void NotifyActivity() noexcept;

    [[nodiscard]] bool IsConnectionAlive() const noexcept { return alive_.load(std::memory_order_acquire); }
    [[nodiscard]] std::uint32_t GetRttMs() const noexcept { return rtt_ms_.load(std::memory_order_acquire); }
    [[nodiscard]] std::uint32_t GetLastRttMs() const noexcept { return GetRttMs(); }

private:
    void MonitorLoop(
        std::stop_token st,
        std::chrono::milliseconds interval,
        std::chrono::milliseconds timeout,
        SendPingCallback on_send_ping,
        TimeoutCallback on_timeout
    );

    Multiplexer* mux_ = nullptr;
    std::jthread worker_thread_;
    std::atomic<std::int64_t> last_activity_ms_{0};
    std::atomic<std::uint32_t> rtt_ms_{0};
    std::atomic<bool> alive_{false};
};

} // namespace rdp::network
