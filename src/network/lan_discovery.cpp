#include "rmt/network/lan_discovery.hpp"
#include "rmt/network/tcp_transport.hpp"

#include <array>
#include <cstring>
#include <format>

#include <winsock2.h>
#include <ws2tcpip.h>

namespace rdp::network {

namespace {

constexpr std::string_view kBeaconMagic = "RDP_BEACON_V1";

std::string ResolveLocalHostname() {
    char buf[256]{};
    if (gethostname(buf, sizeof(buf)) == 0 && buf[0] != '\0') {
        return std::string(buf);
    }
    return "Windows-Host";
}

} // namespace

LanDiscovery::~LanDiscovery() {
    Stop();
}

std::expected<void, std::string> LanDiscovery::StartBroadcaster(
    std::uint16_t discovery_port,
    std::uint16_t service_tcp_port,
    std::string_view hostname
) {
    if (auto wsa = EnsureWinsockInitialized(); !wsa) {
        return std::unexpected(wsa.error());
    }

    if (broadcaster_thread_.joinable()) {
        broadcaster_thread_.request_stop();
        broadcaster_thread_.join();
    }

    std::string host_str = hostname.empty() ? ResolveLocalHostname() : std::string(hostname);
    broadcaster_thread_ = std::jthread([this, discovery_port, service_tcp_port, host = std::move(host_str)](std::stop_token st) {
        BroadcastLoop(st, discovery_port, service_tcp_port, host);
    });

    return {};
}

std::expected<void, std::string> LanDiscovery::StartListener(std::uint16_t discovery_port) {
    if (auto wsa = EnsureWinsockInitialized(); !wsa) {
        return std::unexpected(wsa.error());
    }

    if (listener_thread_.joinable()) {
        listener_thread_.request_stop();
        listener_thread_.join();
    }

    listener_thread_ = std::jthread([this, discovery_port](std::stop_token st) {
        ListenLoop(st, discovery_port);
    });

    return {};
}

void LanDiscovery::Stop() {
    if (broadcaster_thread_.joinable()) {
        broadcaster_thread_.request_stop();
        broadcaster_thread_.join();
    }
    if (listener_thread_.joinable()) {
        listener_thread_.request_stop();
        listener_thread_.join();
    }
}

std::vector<DiscoveredHost> LanDiscovery::GetDiscoveredHosts(std::chrono::seconds max_age) {
    const auto now = std::chrono::steady_clock::now();
    std::vector<DiscoveredHost> result;

    std::scoped_lock lock(hosts_mutex_);
    for (auto it = hosts_.begin(); it != hosts_.end();) {
        if (now - it->second.last_seen > max_age) {
            it = hosts_.erase(it);
        } else {
            result.push_back(it->second);
            ++it;
        }
    }
    return result;
}

void LanDiscovery::BroadcastLoop(
    std::stop_token st,
    std::uint16_t discovery_port,
    std::uint16_t service_tcp_port,
    std::string hostname
) {
    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) {
        return;
    }

    BOOL broadcast_enable = TRUE;
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&broadcast_enable), sizeof(broadcast_enable));

    sockaddr_in bcast_addr{};
    bcast_addr.sin_family = AF_INET;
    bcast_addr.sin_port = htons(discovery_port);
    bcast_addr.sin_addr.s_addr = INADDR_BROADCAST;

    // Формат пакета: "RDP_BEACON_V1|<tcp_port>|<hostname>"
    const std::string payload = std::format("{}|{}|{}", kBeaconMagic, service_tcp_port, hostname);

    while (!st.stop_requested()) {
        sendto(
            sock,
            payload.data(),
            static_cast<int>(payload.size()),
            0,
            reinterpret_cast<const sockaddr*>(&bcast_addr),
            sizeof(bcast_addr)
        );

        for (int i = 0; i < 20 && !st.stop_requested(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }

    closesocket(sock);
}

void LanDiscovery::ListenLoop(std::stop_token st, std::uint16_t discovery_port) {
    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) {
        return;
    }

    BOOL reuse = TRUE;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    DWORD timeout_ms = 250;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));

    sockaddr_in bind_addr{};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_port = htons(discovery_port);
    bind_addr.sin_addr.s_addr = INADDR_ANY;

    if (bind(sock, reinterpret_cast<const sockaddr*>(&bind_addr), sizeof(bind_addr)) == SOCKET_ERROR) {
        closesocket(sock);
        return;
    }

    std::array<char, 512> buffer{};
    while (!st.stop_requested()) {
        sockaddr_in sender_addr{};
        int sender_len = sizeof(sender_addr);
        const int received = recvfrom(
            sock,
            buffer.data(),
            static_cast<int>(buffer.size() - 1),
            0,
            reinterpret_cast<sockaddr*>(&sender_addr),
            &sender_len
        );

        if (received <= 0) {
            continue;
        }

        std::string_view msg(buffer.data(), static_cast<std::size_t>(received));
        if (!msg.starts_with(kBeaconMagic)) {
            continue;
        }

        const std::size_t first_sep = msg.find('|');
        const std::size_t second_sep = (first_sep != std::string_view::npos) ? msg.find('|', first_sep + 1) : std::string_view::npos;
        if (first_sep == std::string_view::npos || second_sep == std::string_view::npos) {
            continue;
        }

        const std::string port_str(msg.substr(first_sep + 1, second_sep - first_sep - 1));
        const std::string host_name(msg.substr(second_sep + 1));
        const std::uint16_t tcp_port = static_cast<std::uint16_t>(std::stoi(port_str));

        char ip_buf[INET_ADDRSTRLEN]{};
        inet_ntop(AF_INET, &sender_addr.sin_addr, ip_buf, sizeof(ip_buf));
        std::string ip_str(ip_buf);

        std::string key = std::format("{}:{}", ip_str, tcp_port);
        std::scoped_lock lock(hosts_mutex_);
        hosts_[key] = DiscoveredHost{
            .hostname = host_name,
            .ip_address = std::move(ip_str),
            .tcp_port = tcp_port,
            .last_seen = std::chrono::steady_clock::now()
        };
    }

    closesocket(sock);
}

} // namespace rdp::network
