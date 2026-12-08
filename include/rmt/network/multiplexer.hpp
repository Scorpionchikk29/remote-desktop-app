#ifdef SendMessage
#undef SendMessage
#endif
#pragma once

#include "rmt/crypto/crypto_session.hpp"
#include "rmt/network/tcp_transport.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <atomic>
#include <deque>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace rdp::network {

enum class ChannelId : std::uint8_t {
    Control   = 0,
    Heartbeat = 1,
    Video     = 2,
    Audio     = 3,
    Input     = 4,
    Clipboard = 5,
    Shell     = 6,
    FileTrans = 7,
    Count     = 8
};

class Multiplexer {
public:
    using ChannelHandler = std::function<void(std::span<const std::uint8_t> payload)>;
    using DisconnectHandler = std::function<void(std::string_view reason)>;

    Multiplexer(TcpTransport& transport, crypto::CryptoSession& crypto);
    ~Multiplexer();

    Multiplexer(const Multiplexer&) = delete;
    Multiplexer& operator=(const Multiplexer&) = delete;

    void RegisterChannel(ChannelId channel, ChannelHandler handler);
    void SetDisconnectHandler(DisconnectHandler handler);

    [[nodiscard]] std::expected<void, std::string> SendMessage(
        ChannelId channel,
        std::span<const std::uint8_t> payload
    );

    void StartReceiveLoop();
    void StopReceiveLoop();
    void Start() { StartReceiveLoop(); }
    void Stop() { StopReceiveLoop(); }
    [[nodiscard]] std::size_t GetPendingSendQueueSize() const noexcept {
        return pending_tx_bytes_.load(std::memory_order_relaxed);
    }

private:
    TcpTransport& transport_;
    crypto::CryptoSession& crypto_;

    mutable std::mutex handlers_mutex_;
    std::array<ChannelHandler, static_cast<std::size_t>(ChannelId::Count)> handlers_{};
    DisconnectHandler disconnect_handler_;

    void ReceiveLoop(std::stop_token st);
    std::atomic<std::size_t> pending_tx_bytes_{0};
    std::jthread rx_thread_;
};

} // namespace rdp::network
