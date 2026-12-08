#include "rmt/network/heartbeat.hpp"

namespace rdp::network {

namespace {

std::int64_t NowSteadyMs() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()
    ).count();
}

std::uint64_t NowSteadyUs() noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()
    ).count());
}

} // namespace

Heartbeat::~Heartbeat() {
    Stop();
}

void Heartbeat::Start(
    std::chrono::milliseconds interval,
    std::chrono::milliseconds timeout,
    SendPingCallback on_send_ping,
    TimeoutCallback on_timeout
) {
    Stop();

    last_activity_ms_.store(NowSteadyMs(), std::memory_order_release);
    rtt_ms_.store(0, std::memory_order_release);
    alive_.store(true, std::memory_order_release);

    worker_thread_ = std::jthread([this, interval, timeout, ping_cb = std::move(on_send_ping), timeout_cb = std::move(on_timeout)](std::stop_token st) mutable {
        MonitorLoop(st, interval, timeout, std::move(ping_cb), std::move(timeout_cb));
    });
}

void Heartbeat::Stop() {
    if (worker_thread_.joinable()) {
        worker_thread_.request_stop();
        worker_thread_.join();
    }
    alive_.store(false, std::memory_order_release);
}

void Heartbeat::OnPongReceived(std::uint64_t echoed_timestamp_us) noexcept {
    NotifyActivity();
    const std::uint64_t now_us = NowSteadyUs();
    if (now_us >= echoed_timestamp_us) {
        const auto rtt = static_cast<std::uint32_t>((now_us - echoed_timestamp_us) / 1000ULL);
        rtt_ms_.store(rtt, std::memory_order_release);
    }
}

void Heartbeat::NotifyActivity() noexcept {
    last_activity_ms_.store(NowSteadyMs(), std::memory_order_release);
}

void Heartbeat::MonitorLoop(
    std::stop_token st,
    std::chrono::milliseconds interval,
    std::chrono::milliseconds timeout,
    SendPingCallback on_send_ping,
    TimeoutCallback on_timeout
) {
    auto next_ping_time = std::chrono::steady_clock::now();

    while (!st.stop_requested()) {
        const auto now = std::chrono::steady_clock::now();
        const std::int64_t elapsed_ms = NowSteadyMs() - last_activity_ms_.load(std::memory_order_acquire);

        if (elapsed_ms > timeout.count()) {
            alive_.store(false, std::memory_order_release);
            if (on_timeout) {
                on_timeout();
            }
            return;
        }

        if (now >= next_ping_time) {
            if (on_send_ping) {
                on_send_ping(NowSteadyUs());
            }
            next_ping_time = now + interval;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

} // namespace rdp::network
