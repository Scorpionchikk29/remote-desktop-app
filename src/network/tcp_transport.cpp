#include "rmt/network/tcp_transport.hpp"

#include <format>
#include <mutex>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

namespace rdp::network {

namespace {

std::string FormatWsaError(std::string_view prefix, int err = WSAGetLastError()) {
    return std::format("{} (WSAError: {})", prefix, err);
}

void ConfigureSocketOptions(SOCKET sock) {
    BOOL nodelay = TRUE;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));

    BOOL keepalive = TRUE;
    setsockopt(sock, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&keepalive), sizeof(keepalive));
}

} // namespace

std::expected<void, std::string> EnsureWinsockInitialized() {
    static const int init_res = []() {
        WSADATA wsa_data{};
        return WSAStartup(MAKEWORD(2, 2), &wsa_data);
    }();
    if (init_res != 0) {
        return std::unexpected(std::format("WSAStartup failed: {}", init_res));
    }
    return {};
}

WinsockGuard::WinsockGuard() {
    WSADATA wsa_data{};
    WSAStartup(MAKEWORD(2, 2), &wsa_data);
}

WinsockGuard::~WinsockGuard() {
    WSACleanup();
}

struct TcpTransport::Impl {
    SOCKET sock = INVALID_SOCKET;
    std::string peer_address;
    std::mutex send_mutex;
};

TcpTransport::TcpTransport() : impl_(std::make_unique<Impl>()) {}

TcpTransport::~TcpTransport() {
    Disconnect();
}

TcpTransport::TcpTransport(TcpTransport&& other) noexcept : impl_(std::move(other.impl_)) {}

TcpTransport& TcpTransport::operator=(TcpTransport&& other) noexcept {
    if (this != &other) {
        Disconnect();
        impl_ = std::move(other.impl_);
    }
    return *this;
}

std::expected<void, std::string> TcpTransport::BindAndListen(std::string_view bind_ip, std::uint16_t port) {
    Disconnect();

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        return std::unexpected(FormatWsaError("Не удалось создать сокет"));
    }

    BOOL reuse = TRUE;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, std::string(bind_ip).c_str(), &addr.sin_addr) != 1) {
        closesocket(s);
        return std::unexpected(std::format("Некорректный адрес привязки: {}", bind_ip));
    }

    if (bind(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        const int err = WSAGetLastError();
        closesocket(s);
        return std::unexpected(FormatWsaError("Ошибка bind()", err));
    }

    if (listen(s, SOMAXCONN) == SOCKET_ERROR) {
        const int err = WSAGetLastError();
        closesocket(s);
        return std::unexpected(FormatWsaError("Ошибка listen()", err));
    }

    impl_->sock = s;
    return {};
}

std::expected<TcpTransport, std::string> TcpTransport::AcceptClient() {
    if (!impl_ || impl_->sock == INVALID_SOCKET) {
        return std::unexpected("Серверный сокет не инициализирован.");
    }

    sockaddr_in client_addr{};
    int addr_len = sizeof(client_addr);
    SOCKET client_sock = accept(impl_->sock, reinterpret_cast<sockaddr*>(&client_addr), &addr_len);
    if (client_sock == INVALID_SOCKET) {
        return std::unexpected(FormatWsaError("Ошибка accept()"));
    }

    ConfigureSocketOptions(client_sock);

    char ip_buf[INET_ADDRSTRLEN]{};
    inet_ntop(AF_INET, &client_addr.sin_addr, ip_buf, sizeof(ip_buf));

    TcpTransport client;
    client.impl_->sock = client_sock;
    client.impl_->peer_address = std::format("{}:{}", ip_buf, ntohs(client_addr.sin_port));
    return client;
}

std::expected<void, std::string> TcpTransport::ConnectToHost(std::string_view host_ip, std::uint16_t port, std::uint32_t timeout_ms) {
    Disconnect();

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        return std::unexpected(FormatWsaError("Не удалось создать клиентский сокет"));
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, std::string(host_ip).c_str(), &addr.sin_addr) != 1) {
        closesocket(s);
        return std::unexpected(std::format("Некорректный IP хоста: {}", host_ip));
    }

    u_long non_blocking = 1;
    ioctlsocket(s, FIONBIO, &non_blocking);

    int res = connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    if (res == SOCKET_ERROR) {
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK) {
            closesocket(s);
            return std::unexpected(FormatWsaError("Ошибка connect()", err));
        }

        fd_set write_set;
        FD_ZERO(&write_set);
        FD_SET(s, &write_set);

        timeval tv{};
        tv.tv_sec = static_cast<long>(timeout_ms / 1000);
        tv.tv_usec = static_cast<long>((timeout_ms % 1000) * 1000);

        res = select(0, nullptr, &write_set, nullptr, &tv);
        if (res <= 0) {
            closesocket(s);
            return std::unexpected(res == 0 ? "Таймаут подключения к хосту." : FormatWsaError("Ошибка select()"));
        }

        int opt_err = 0;
        int opt_len = sizeof(opt_err);
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&opt_err), &opt_len);
        if (opt_err != 0) {
            closesocket(s);
            return std::unexpected(FormatWsaError("Соединение отклонено хостом", opt_err));
        }
    }

    u_long blocking = 0;
    ioctlsocket(s, FIONBIO, &blocking);
    ConfigureSocketOptions(s);

    impl_->sock = s;
    impl_->peer_address = std::format("{}:{}", host_ip, port);
    return {};
}

std::expected<void, std::string> TcpTransport::SendRaw(std::span<const std::uint8_t> data) {
    if (!IsConnected()) {
        return std::unexpected("Сокет не подключён.");
    }

    std::scoped_lock lock(impl_->send_mutex);
    std::size_t total_sent = 0;
    while (total_sent < data.size()) {
        const int remaining = static_cast<int>(std::min<std::size_t>(data.size() - total_sent, 0x7FFFFFFF));
        const int sent = send(
            impl_->sock,
            reinterpret_cast<const char*>(data.data() + total_sent),
            remaining,
            0
        );
        if (sent == SOCKET_ERROR || sent == 0) {
            return std::unexpected(FormatWsaError("Ошибка отправки данных по TCP"));
        }
        total_sent += static_cast<std::size_t>(sent);
    }
    return {};
}

std::expected<void, std::string> TcpTransport::ReceiveRaw(std::span<std::uint8_t> buffer) {
    if (!IsConnected()) {
        return std::unexpected("Сокет не подключён.");
    }

    std::size_t total_read = 0;
    while (total_read < buffer.size()) {
        const int remaining = static_cast<int>(std::min<std::size_t>(buffer.size() - total_read, 0x7FFFFFFF));
        const int recvd = recv(
            impl_->sock,
            reinterpret_cast<char*>(buffer.data() + total_read),
            remaining,
            0
        );
        if (recvd == 0) {
            return std::unexpected("Удалённая сторона закрыла соединение.");
        }
        if (recvd == SOCKET_ERROR) {
            return std::unexpected(FormatWsaError("Ошибка чтения данных из TCP"));
        }
        total_read += static_cast<std::size_t>(recvd);
    }
    return {};
}

std::expected<std::vector<std::uint8_t>, std::string> TcpTransport::ReceiveExact(std::size_t size) {
    std::vector<std::uint8_t> buf(size);
    if (auto res = ReceiveRaw(buf); !res) {
        return std::unexpected(res.error());
    }
    return buf;
}

void TcpTransport::Disconnect() noexcept {
    if (impl_ && impl_->sock != INVALID_SOCKET) {
        shutdown(impl_->sock, SD_BOTH);
        closesocket(impl_->sock);
        impl_->sock = INVALID_SOCKET;
        impl_->peer_address.clear();
    }
}

bool TcpTransport::IsConnected() const noexcept {
    return impl_ && impl_->sock != INVALID_SOCKET;
}

std::string TcpTransport::GetPeerAddress() const {
    return impl_ ? impl_->peer_address : std::string{};
}

} // namespace rdp::network
