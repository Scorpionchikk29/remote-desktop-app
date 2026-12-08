#include "rmt/network/multiplexer.hpp"
#include <cstring>
#include <format>

namespace rdp::network {

Multiplexer::Multiplexer(TcpTransport& transport, crypto::CryptoSession& crypto)
    : transport_(transport), crypto_(crypto) {}

Multiplexer::~Multiplexer() {
    StopReceiveLoop();
}

void Multiplexer::RegisterChannel(ChannelId channel, ChannelHandler handler) {
    const auto idx = static_cast<std::size_t>(channel);
    if (idx >= handlers_.size()) return;
    std::scoped_lock lock(handlers_mutex_);
    handlers_[idx] = std::move(handler);
}

void Multiplexer::SetDisconnectHandler(DisconnectHandler handler) {
    std::scoped_lock lock(handlers_mutex_);
    disconnect_handler_ = std::move(handler);
}

std::expected<void, std::string> Multiplexer::SendMessage(
    ChannelId channel,
    std::span<const std::uint8_t> payload
) {
    std::vector<std::uint8_t> plain(1 + payload.size());
    plain[0] = static_cast<std::uint8_t>(channel);
    if (!payload.empty()) {
        std::memcpy(plain.data() + 1, payload.data(), payload.size());
    }

    auto enc = crypto_.EncryptPacket(plain);
    if (!enc) {
        return std::unexpected(enc.error());
    }

    const auto frame_len = static_cast<std::uint32_t>(enc->size());
    std::vector<std::uint8_t> wire(sizeof(std::uint32_t) + enc->size());
    std::memcpy(wire.data(), &frame_len, sizeof(std::uint32_t));
    std::memcpy(wire.data() + sizeof(std::uint32_t), enc->data(), enc->size());

    pending_tx_bytes_.fetch_add(wire.size(), std::memory_order_relaxed);
    auto send_res = transport_.SendRaw(wire);
    pending_tx_bytes_.fetch_sub(wire.size(), std::memory_order_relaxed);
    return send_res;
}

void Multiplexer::StartReceiveLoop() {
    if (rx_thread_.joinable()) return;
    rx_thread_ = std::jthread([this](std::stop_token st) { ReceiveLoop(st); });
}

void Multiplexer::StopReceiveLoop() {
    if (rx_thread_.joinable()) {
        rx_thread_.request_stop();
        transport_.Disconnect();
        rx_thread_.join();
    }
}

void Multiplexer::ReceiveLoop(std::stop_token st) {
    while (!st.stop_requested() && transport_.IsConnected()) {
        auto len_res = transport_.ReceiveExact(sizeof(std::uint32_t));
        if (!len_res) {
            DisconnectHandler cb;
            {
                std::scoped_lock lock(handlers_mutex_);
                cb = disconnect_handler_;
            }
            if (cb && !st.stop_requested()) cb(len_res.error());
            break;
        }

        std::uint32_t frame_len = 0;
        std::memcpy(&frame_len, len_res->data(), sizeof(std::uint32_t));
        if (frame_len == 0 || frame_len > 32 * 1024 * 1024) {
            break;
        }

        auto body_res = transport_.ReceiveExact(frame_len);
        if (!body_res) break;

        auto plain_res = crypto_.DecryptPacket(*body_res);
        if (!plain_res || plain_res->empty()) continue;

        const auto ch_idx = static_cast<std::size_t>((*plain_res)[0]);
        ChannelHandler handler;
        {
            std::scoped_lock lock(handlers_mutex_);
            if (ch_idx < handlers_.size()) {
                handler = handlers_[ch_idx];
            }
        }
        if (handler) {
            handler(std::span<const std::uint8_t>(plain_res->data() + 1, plain_res->size() - 1));
        }
    }
}

} // namespace rdp::network
