#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rdp::network {

[[nodiscard]] std::expected<void, std::string> EnsureWinsockInitialized();

[[nodiscard]] std::expected<void, std::string> EnsureWinsockInitialized();

struct WinsockGuard {
    WinsockGuard();
    ~WinsockGuard();
    WinsockGuard(const WinsockGuard&) = delete;
    WinsockGuard& operator=(const WinsockGuard&) = delete;
};

class TcpTransport {
public:
    TcpTransport();
    ~TcpTransport();

    TcpTransport(const TcpTransport&) = delete;
    TcpTransport& operator=(const TcpTransport&) = delete;
    TcpTransport(TcpTransport&&) noexcept;
    TcpTransport& operator=(TcpTransport&&) noexcept;

    [[nodiscard]] std::expected<void, std::string> BindAndListen(std::string_view bind_ip, std::uint16_t port);
    [[nodiscard]] std::expected<TcpTransport, std::string> AcceptClient();
    [[nodiscard]] std::expected<void, std::string> ConnectToHost(std::string_view host_ip, std::uint16_t port, std::uint32_t timeout_ms = 5000);

    [[nodiscard]] std::expected<void, std::string> SendRaw(std::span<const std::uint8_t> data);
    [[nodiscard]] std::expected<void, std::string> ReceiveRaw(std::span<std::uint8_t> buffer);
    [[nodiscard]] std::expected<std::vector<std::uint8_t>, std::string> ReceiveExact(std::size_t size);

    void Disconnect() noexcept;
    [[nodiscard]] bool IsConnected() const noexcept;
    [[nodiscard]] std::string GetPeerAddress() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace rdp::network
