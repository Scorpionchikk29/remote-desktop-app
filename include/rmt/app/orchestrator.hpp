#pragma once

#include "rmt/audio/wasapi_capturer.hpp"
#include "rmt/audio/wasapi_player.hpp"
#include "rmt/common/app_context.hpp"
#include "rmt/crypto/crypto_session.hpp"
#include "rmt/fs/host_fs_provider.hpp"
#include "rmt/fs/transfer_engine.hpp"
#include "rmt/input/clipboard_sync.hpp"
#include "rmt/input/host_injector.hpp"
#include "rmt/input/master_capture.hpp"
#include "rmt/input/sys_key_hook.hpp"
#include "rmt/network/heartbeat.hpp"
#include "rmt/network/lan_discovery.hpp"
#include "rmt/network/multiplexer.hpp"
#include "rmt/network/tcp_transport.hpp"
#include "rmt/shell/ansi_parser.hpp"
#include "rmt/shell/conpty_session.hpp"
#include "rmt/shell/stream_worker.hpp"
#include "rmt/video/dxgi_capturer.hpp"
#include "rmt/video/gpu_renderer.hpp"
#include "rmt/video/rate_controller.hpp"
#include "rmt/video/tile_encoder.hpp"

#include <atomic>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace rdp::app {

enum class SessionState : std::uint8_t {
    Idle,
    HostingWaiting,
    Connecting,
    Connected,
    Disconnecting,
    Error
};

class Orchestrator {
public:
    using StateChangedCallback = std::function<void(SessionState, std::string_view status_msg)>;

    Orchestrator();
    ~Orchestrator();

    Orchestrator(const Orchestrator&) = delete;
    Orchestrator& operator=(const Orchestrator&) = delete;

    void SetStateChangedCallback(StateChangedCallback cb);
    void SetGpuRenderer(video::GpuRenderer* renderer) noexcept { gpu_renderer_ = renderer; }

    // Запуск в режиме удалённого хоста (ожидание входящих подключений + LAN-маяк)
    [[nodiscard]] std::expected<void, std::string> StartHostMode(
        std::uint16_t port,
        std::string_view password
    );

    // Запуск фонового поиска хостов в локальной сети (для стартового меню клиента)
    [[nodiscard]] std::expected<void, std::string> StartLanDiscovery(std::uint16_t discovery_port = 3391);
    void StopLanDiscovery();
    [[nodiscard]] std::vector<network::DiscoveredHost> GetDiscoveredHosts() const;

    // Подключение к удалённому хосту в режиме управляющего клиента
    [[nodiscard]] std::expected<void, std::string> ConnectToPeer(
        std::string_view ip,
        std::uint16_t port,
        std::string_view password
    );

    // Остановка текущей сессии и освобождение всех подсистем
    void Shutdown();

    [[nodiscard]] SessionState GetState() const noexcept { return state_.load(std::memory_order_acquire); }
    [[nodiscard]] std::string GetStatusMessage() const;
    [[nodiscard]] std::uint32_t GetCurrentRttMs() const noexcept;

    // Методы отправки данных со стороны клиента (UI / Input / Shell / FS)
    void SendInputPacket(const input::InputPacket& pkt);
    void SendShellInput(std::string_view utf8_input);
    void SendShellResize(std::uint16_t cols, std::uint16_t rows);
    void RequestRemoteDirectory(std::string_view path);

    // Доступ к компонентам для окон интерфейса
    [[nodiscard]] shell::AnsiParser& GetTerminalParser() noexcept { return ansi_parser_; }
    [[nodiscard]] fs::TransferEngine* GetTransferEngine() noexcept { return transfer_engine_.get(); }
    [[nodiscard]] input::MasterCapture& GetMasterCapture() noexcept { return master_capture_; }
    [[nodiscard]] input::SysKeyHook& GetSysKeyHook() noexcept { return sys_key_hook_; }

    // Кэшированный список файлов удалённой директории для файлового менеджера
    [[nodiscard]] std::vector<fs::FileEntry> GetCachedRemoteEntries() const;
    [[nodiscard]] std::string GetCachedRemotePath() const;

private:
    void SetState(SessionState new_state, std::string msg);

    // Криптографическое рукопожатие X25519 + HMAC-SHA256
    [[nodiscard]] std::expected<void, std::string> PerformHostHandshake(
        network::TcpTransport& client_sock,
        std::string_view password
    );
    [[nodiscard]] std::expected<void, std::string> PerformMasterHandshake(
        network::TcpTransport& server_sock,
        std::string_view password
    );

    // Настройка каналов мультиплексора и запуск рабочих потоков
    void SetupHostChannels();
    void SetupMasterChannels();
    void HostAcceptLoop(std::stop_token stop_token, std::uint16_t port, std::string password);
    void HostVideoLoop(std::stop_token stop_token);
    void FsTransferLoop(std::stop_token stop_token);

    std::atomic<SessionState> state_{SessionState::Idle};
    mutable std::mutex status_mutex_;
    std::string status_message_ = "Готов к работе";
    StateChangedCallback on_state_changed_;

    // Сетевой и криптографический слой
    std::unique_ptr<network::TcpTransport> listen_socket_;
    std::unique_ptr<network::TcpTransport> peer_socket_;
    std::unique_ptr<crypto::CryptoSession> crypto_session_;
    std::unique_ptr<network::Multiplexer> multiplexer_;
    std::unique_ptr<network::Heartbeat> heartbeat_;
    std::unique_ptr<network::LanDiscovery> lan_discovery_;

    // Видео и аудио
    std::unique_ptr<video::DxgiCapturer> dxgi_capturer_;
    std::unique_ptr<video::TileEncoder> tile_encoder_;
    std::unique_ptr<video::RateController> rate_controller_;
    video::GpuRenderer* gpu_renderer_ = nullptr;

    std::unique_ptr<audio::WasapiCapturer> wasapi_capturer_;
    std::unique_ptr<audio::WasapiPlayer> wasapi_player_;

    // Ввод и буфер обмена
    input::MasterCapture master_capture_;
    input::SysKeyHook sys_key_hook_;
    std::unique_ptr<input::HostInjector> host_injector_;
    std::unique_ptr<input::ClipboardSync> clipboard_sync_;

    // Терминал и файловый менеджер
    std::unique_ptr<shell::ConPtySession> conpty_session_;
    std::unique_ptr<shell::StreamWorker> stream_worker_;
    shell::AnsiParser ansi_parser_{120, 30};

    std::unique_ptr<fs::TransferEngine> transfer_engine_;
    mutable std::mutex remote_fs_mutex_;
    std::string cached_remote_path_ = "C:\\";
    std::vector<fs::FileEntry> cached_remote_entries_;

    // Рабочие потоки
    std::jthread host_accept_thread_;
    std::jthread host_video_thread_;
    std::jthread fs_worker_thread_;
};

} // namespace rdp::app
