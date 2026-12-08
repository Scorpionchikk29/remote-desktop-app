#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace rdp::network {

struct DiscoveredHost {
    std::string hostname;
    std::string ip_address;
    std::uint16_t tcp_port = 3390;
    std::chrono::steady_clock::time_point last_seen;
};

class LanDiscovery {
public:
    LanDiscovery() = default;
    ~LanDiscovery();

    LanDiscovery(const LanDiscovery&) = delete;
    LanDiscovery& operator=(const LanDiscovery&) = delete;

    // Запуск широковещательной рассылки маяков от имени хоста
    [[nodiscard]] std::expected<void, std::string> StartBroadcaster(
        std::uint16_t discovery_port,
        std::uint16_t service_tcp_port,
        std::string_view hostname = {}
    );

    // Запуск прослушивания маяков в локальной сети (на стороне клиента)
    [[nodiscard]] std::expected<void, std::string> StartListener(std::uint16_t discovery_port);

    // Остановка всех фоновых потоков обнаружения
    void Stop();

    // Получение актуального списка хостов (с автоматической очисткой устаревших)
    [[nodiscard]] std::vector<DiscoveredHost> GetDiscoveredHosts(
        std::chrono::seconds max_age = std::chrono::seconds(10)
    );

private:
    void BroadcastLoop(std::stop_token st, std::uint16_t discovery_port, std::uint16_t service_tcp_port, std::string hostname);
    void ListenLoop(std::stop_token st, std::uint16_t discovery_port);

    std::jthread broadcaster_thread_;
    std::jthread listener_thread_;

    mutable std::mutex hosts_mutex_;
    std::unordered_map<std::string, DiscoveredHost> hosts_;
};

} // namespace rdp::network
