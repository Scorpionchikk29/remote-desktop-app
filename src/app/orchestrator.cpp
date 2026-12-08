#ifdef SendMessage
#undef SendMessage
#endif
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#endif
#include "rmt/app/orchestrator.hpp"

#include <array>
#include <chrono>
#include <cstring>
#include <format>

namespace rdp::app {

namespace {

constexpr std::uint32_t kHandshakeMagic = 0x52445031; // "RDP1"

enum class HeartbeatMsgType : std::uint8_t {
    Ping = 1,
    Pong = 2
};

enum class ShellMsgType : std::uint8_t {
    Input  = 1,
    Output = 2,
    Resize = 3
};

} // namespace

Orchestrator::Orchestrator() = default;

Orchestrator::~Orchestrator() {
    Shutdown();
}

void Orchestrator::SetStateChangedCallback(StateChangedCallback cb) {
    std::scoped_lock lock(status_mutex_);
    on_state_changed_ = std::move(cb);
}

void Orchestrator::SetState(SessionState new_state, std::string msg) {
    state_.store(new_state, std::memory_order_release);
    StateChangedCallback cb_copy;
    {
        std::scoped_lock lock(status_mutex_);
        status_message_ = msg;
        cb_copy = on_state_changed_;
    }
    common::LogInfo(std::format("[Orchestrator] {}", msg));
    if (cb_copy) {
        cb_copy(new_state, msg);
    }
}

std::string Orchestrator::GetStatusMessage() const {
    std::scoped_lock lock(status_mutex_);
    return status_message_;
}

std::uint32_t Orchestrator::GetCurrentRttMs() const noexcept {
    return heartbeat_ ? heartbeat_->GetRttMs() : 0;
}

std::expected<void, std::string> Orchestrator::StartLanDiscovery(std::uint16_t discovery_port) {
    if (!lan_discovery_) {
        lan_discovery_ = std::make_unique<network::LanDiscovery>();
    }
    return lan_discovery_->StartListener(discovery_port);
}

void Orchestrator::StopLanDiscovery() {
    if (lan_discovery_) {
        lan_discovery_->Stop();
    }
}

std::vector<network::DiscoveredHost> Orchestrator::GetDiscoveredHosts() const {
    if (!lan_discovery_) {
        return {};
    }
    return lan_discovery_->GetDiscoveredHosts();
}

std::expected<void, std::string> Orchestrator::StartHostMode(
    std::uint16_t port,
    std::string_view password
) {
    Shutdown();

    listen_socket_ = std::make_unique<network::TcpTransport>();
    if (auto res = listen_socket_->BindAndListen("0.0.0.0", port); !res) {
        SetState(SessionState::Error, res.error());
        return std::unexpected(res.error());
    }

    // Запускаем широковещательный маяк в LAN
    lan_discovery_ = std::make_unique<network::LanDiscovery>();
    char host_name[256] = "Windows-Host";
    gethostname(host_name, sizeof(host_name));
    (void)lan_discovery_->StartBroadcaster(3391, port, host_name);

    SetState(SessionState::HostingWaiting, std::format("Ожидание подключения на порту {}...", port));

    host_accept_thread_ = std::jthread([this, port, pwd = std::string(password)](std::stop_token st) {
        HostAcceptLoop(st, port, pwd);
    });

    return {};
}

std::expected<void, std::string> Orchestrator::ConnectToPeer(
    std::string_view ip,
    std::uint16_t port,
    std::string_view password
) {
    Shutdown();
    SetState(SessionState::Connecting, std::format("Подключение к {}:{}...", ip, port));

    peer_socket_ = std::make_unique<network::TcpTransport>();
    if (auto res = peer_socket_->ConnectToHost(ip, port, 5000); !res) {
        SetState(SessionState::Error, res.error());
        return std::unexpected(res.error());
    }

    crypto_session_ = std::make_unique<crypto::CryptoSession>();
    if (auto hs = PerformMasterHandshake(*peer_socket_, password); !hs) {
        peer_socket_->Disconnect();
        SetState(SessionState::Error, hs.error());
        return std::unexpected(hs.error());
    }

    multiplexer_ = std::make_unique<network::Multiplexer>(*peer_socket_, *crypto_session_);
    transfer_engine_ = std::make_unique<fs::TransferEngine>([this](std::vector<std::uint8_t>&& pkt) {
        if (multiplexer_) {
            (void)multiplexer_->SendMessage(network::ChannelId::FileTrans, pkt);
        }
    });

    SetupMasterChannels();
    multiplexer_->StartReceiveLoop();

    // Запуск Heartbeat и аудиоплеера
    heartbeat_ = std::make_unique<network::Heartbeat>(*multiplexer_);
    heartbeat_->Start(
        std::chrono::milliseconds(1000),
        std::chrono::milliseconds(8000),
        [this](std::uint64_t ts_us) {
            if (!multiplexer_) return;
            std::vector<std::uint8_t> pkt(1 + sizeof(std::uint64_t));
            pkt[0] = static_cast<std::uint8_t>(HeartbeatMsgType::Ping);
            std::memcpy(pkt.data() + 1, &ts_us, sizeof(std::uint64_t));
            (void)multiplexer_->SendMessage(network::ChannelId::Heartbeat, pkt);
        },
        [this]() {
            SetState(SessionState::Error, "Соединение потеряно (таймаут Heartbeat).");
        }
    );

    const auto cfg = common::AppContext::Instance().GetConfig();
    if (cfg.enable_audio) {
        wasapi_player_ = std::make_unique<audio::WasapiPlayer>();
        if (auto aud = wasapi_player_->InitializePlayback(); !aud) {
            common::LogWarn(std::format("Аудиоплеер не инициализирован: {}", aud.error()));
        }
    }

    if (cfg.enable_clipboard_sync) {
        clipboard_sync_ = std::make_unique<input::ClipboardSync>();
        (void)clipboard_sync_->StartMonitor([this](const input::ClipboardPayload& payload) {
            if (multiplexer_) {
                auto raw = input::ClipboardSync::Serialize(payload);
                (void)multiplexer_->SendMessage(network::ChannelId::Clipboard, raw);
            }
        });
    }

    (void)sys_key_hook_.InstallHook([this](const input::InputPacket& pkt) {
        SendInputPacket(pkt);
    });

    fs_worker_thread_ = std::jthread([this](std::stop_token st) {
        FsTransferLoop(st);
    });

    SetState(SessionState::Connected, std::format("Подключено к {}:{}", ip, port));
    RequestRemoteDirectory("C:\\");
    return {};
}

void Orchestrator::Shutdown() {
    if (state_.load(std::memory_order_acquire) == SessionState::Idle) {
        return;
    }

    state_.store(SessionState::Disconnecting, std::memory_order_release);

    sys_key_hook_.RemoveHook();

    if (clipboard_sync_) {
        clipboard_sync_->StopMonitor();
        clipboard_sync_.reset();
    }

    if (host_video_thread_.joinable()) {
        host_video_thread_.request_stop();
        host_video_thread_.join();
    }

    if (fs_worker_thread_.joinable()) {
        fs_worker_thread_.request_stop();
        fs_worker_thread_.join();
    }

    if (stream_worker_) {
        stream_worker_->StopReading();
        stream_worker_.reset();
    }

    if (conpty_session_) {
        conpty_session_->Terminate();
        conpty_session_.reset();
    }

    if (wasapi_capturer_) {
        wasapi_capturer_->StopCapture();
        wasapi_capturer_.reset();
    }

    if (wasapi_player_) {
        wasapi_player_->StopPlayback();
        wasapi_player_.reset();
    }

    if (heartbeat_) {
        heartbeat_->Stop();
        heartbeat_.reset();
    }

    if (multiplexer_) {
        multiplexer_->StopReceiveLoop();
        multiplexer_.reset();
    }

    if (listen_socket_) {
        listen_socket_->Disconnect();
    }
    if (peer_socket_) {
        peer_socket_->Disconnect();
    }

    if (host_accept_thread_.joinable()) {
        host_accept_thread_.request_stop();
        host_accept_thread_.join();
    }

    if (host_injector_) {
        host_injector_->ReleaseAllKeys();
        host_injector_.reset();
    }

    if (lan_discovery_) {
        lan_discovery_->Stop();
        lan_discovery_.reset();
    }

    transfer_engine_.reset();
    dxgi_capturer_.reset();
    tile_encoder_.reset();
    rate_controller_.reset();
    crypto_session_.reset();
    peer_socket_.reset();
    listen_socket_.reset();

    SetState(SessionState::Idle, "Сессия завершена");
}

std::expected<void, std::string> Orchestrator::PerformHostHandshake(
    network::TcpTransport& client_sock,
    std::string_view password
) {
    // 1. Приём Hello от клиента: [Magic 4B] + [ClientPubKey 32B]
    std::array<std::uint8_t, 4 + crypto::kX25519KeySize> client_hello{};
    if (auto res = client_sock.ReceiveRaw(client_hello); !res) {
        return std::unexpected(std::format("Ошибка чтения ClientHello: {}", res.error()));
    }

    std::uint32_t magic = 0;
    std::memcpy(&magic, client_hello.data(), 4);
    if (magic != kHandshakeMagic) {
        return std::unexpected("Некорректный заголовок протокола при подключении.");
    }

    crypto_session_ = std::make_unique<crypto::CryptoSession>();
    auto server_pub = crypto_session_->GenerateKeyPair();
    if (!server_pub) {
        return std::unexpected(server_pub.error());
    }

    std::span<const std::uint8_t, crypto::kX25519KeySize> client_pub(
        client_hello.data() + 4,
        crypto::kX25519KeySize
    );
    if (auto der = crypto_session_->DeriveSharedSecret(client_pub); !der) {
        return std::unexpected(der.error());
    }

    // 2. Отправка ServerHello: [ServerPubKey 32B] + [Challenge 32B]
    auto challenge = crypto::CryptoSession::GenerateChallenge();
    if (!challenge) {
        return std::unexpected(challenge.error());
    }

    std::array<std::uint8_t, crypto::kX25519KeySize + crypto::kChallengeSize> server_hello{};
    std::memcpy(server_hello.data(), server_pub->data(), crypto::kX25519KeySize);
    std::memcpy(server_hello.data() + crypto::kX25519KeySize, challenge->data(), crypto::kChallengeSize);

    if (auto send_res = client_sock.SendRaw(server_hello); !send_res) {
        return std::unexpected(send_res.error());
    }

    // 3. Проверка ответа клиента: [HMAC-SHA256 32B]
    crypto::HmacDigest client_hmac{};
    if (auto recv_hmac = client_sock.ReceiveRaw(client_hmac); !recv_hmac) {
        return std::unexpected(recv_hmac.error());
    }

    const bool auth_ok = crypto::CryptoSession::VerifyPasswordHmac(password, *challenge, client_hmac);
    const std::uint8_t auth_status = auth_ok ? 1 : 0;
    (void)client_sock.SendRaw(std::span<const std::uint8_t>(&auth_status, 1));

    if (!auth_ok) {
        return std::unexpected("Неверный пароль доступа от клиента.");
    }

    return {};
}

std::expected<void, std::string> Orchestrator::PerformMasterHandshake(
    network::TcpTransport& server_sock,
    std::string_view password
) {
    auto client_pub = crypto_session_->GenerateKeyPair();
    if (!client_pub) {
        return std::unexpected(client_pub.error());
    }

    // 1. Отправка ClientHello
    std::array<std::uint8_t, 4 + crypto::kX25519KeySize> client_hello{};
    std::memcpy(client_hello.data(), &kHandshakeMagic, 4);
    std::memcpy(client_hello.data() + 4, client_pub->data(), crypto::kX25519KeySize);

    if (auto send_res = server_sock.SendRaw(client_hello); !send_res) {
        return std::unexpected(send_res.error());
    }

    // 2. Приём ServerHello
    std::array<std::uint8_t, crypto::kX25519KeySize + crypto::kChallengeSize> server_hello{};
    if (auto recv_res = server_sock.ReceiveRaw(server_hello); !recv_res) {
        return std::unexpected(recv_res.error());
    }

    std::span<const std::uint8_t, crypto::kX25519KeySize> server_pub(
        server_hello.data(),
        crypto::kX25519KeySize
    );
    if (auto der = crypto_session_->DeriveSharedSecret(server_pub); !der) {
        return std::unexpected(der.error());
    }

    std::span<const std::uint8_t, crypto::kChallengeSize> challenge(
        server_hello.data() + crypto::kX25519KeySize,
        crypto::kChallengeSize
    );

    // 3. Вычисление и отправка HMAC пароля
    auto hmac = crypto::CryptoSession::ComputePasswordHmac(password, challenge);
    if (!hmac) {
        return std::unexpected(hmac.error());
    }
    if (auto send_hmac = server_sock.SendRaw(*hmac); !send_hmac) {
        return std::unexpected(send_hmac.error());
    }

    std::uint8_t auth_status = 0;
    if (auto recv_ack = server_sock.ReceiveRaw(std::span<std::uint8_t>(&auth_status, 1)); !recv_ack) {
        return std::unexpected(recv_ack.error());
    }

    if (auth_status != 1) {
        return std::unexpected("Аутентификация отклонена: неверный пароль.");
    }

    return {};
}

void Orchestrator::HostAcceptLoop(std::stop_token stop_token, std::uint16_t port, std::string password) {
    while (!stop_token.stop_requested() && listen_socket_ && listen_socket_->IsConnected()) {
        auto client_res = listen_socket_->AcceptClient();
        if (!client_res) {
            if (!stop_token.stop_requested()) {
                common::LogWarn(std::format("AcceptClient: {}", client_res.error()));
            }
            break;
        }

        auto client = std::make_unique<network::TcpTransport>(std::move(*client_res));
        if (auto hs = PerformHostHandshake(*client, password); !hs) {
            common::LogWarn(std::format("Отклонено подключение: {}", hs.error()));
            client->Disconnect();
            continue;
        }

        peer_socket_ = std::move(client);
        multiplexer_ = std::make_unique<network::Multiplexer>(*peer_socket_, *crypto_session_);
        host_injector_ = std::make_unique<input::HostInjector>();
        transfer_engine_ = std::make_unique<fs::TransferEngine>([this](std::vector<std::uint8_t>&& pkt) {
            if (multiplexer_) {
                (void)multiplexer_->SendMessage(network::ChannelId::FileTrans, pkt);
            }
        });

        SetupHostChannels();
        multiplexer_->Start();

        heartbeat_ = std::make_unique<network::Heartbeat>(*multiplexer_);
        heartbeat_->Start(
            std::chrono::milliseconds(1000),
            std::chrono::milliseconds(8000),
            [this](std::uint64_t ts_us) {
                if (!multiplexer_) return;
                std::vector<std::uint8_t> pkt(1 + sizeof(std::uint64_t));
                pkt[0] = static_cast<std::uint8_t>(HeartbeatMsgType::Ping);
                std::memcpy(pkt.data() + 1, &ts_us, sizeof(std::uint64_t));
                (void)multiplexer_->SendMessage(network::ChannelId::Heartbeat, pkt);
            },
            [this]() {
                common::LogWarn("Таймаут Heartbeat от клиента.");
                if (peer_socket_) peer_socket_->Disconnect();
            }
        );



        const auto cfg = common::AppContext::Instance().GetConfig();
        if (cfg.enable_audio) {
            wasapi_capturer_ = std::make_unique<audio::WasapiCapturer>();
            if (wasapi_capturer_->InitializeLoopback()) {
                (void)wasapi_capturer_->StartCapture([this](std::span<const std::uint8_t> opus_pkt) {
                    if (multiplexer_) {
                        (void)multiplexer_->SendMessage(network::ChannelId::Audio, opus_pkt);
                    }
                });
            }
        }

        if (cfg.enable_clipboard_sync) {
            clipboard_sync_ = std::make_unique<input::ClipboardSync>();
            (void)clipboard_sync_->StartMonitor([this](const input::ClipboardPayload& payload) {
                if (multiplexer_) {
                    auto raw = input::ClipboardSync::Serialize(payload);
                    (void)multiplexer_->SendMessage(network::ChannelId::Clipboard, raw);
                }
            });
        }

        fs_worker_thread_ = std::jthread([this](std::stop_token st) {
            FsTransferLoop(st);
        });

        SetState(SessionState::Connected, std::format("Клиент подключён (порт {})", port));

        // Запуск захвата видео ПОСЛЕ перевода состояния в Connected
        host_video_thread_ = std::jthread([this](std::stop_token st) {
            HostVideoLoop(st);
        });
        break;
    }
}

void Orchestrator::SetupHostChannels() {
    // Канал Heartbeat
    multiplexer_->RegisterChannel(network::ChannelId::Heartbeat, [this](std::span<const std::uint8_t> data) {
        if (heartbeat_) heartbeat_->NotifyActivity();
        if (data.size() < 1 + sizeof(std::uint64_t)) return;
        const auto type = static_cast<HeartbeatMsgType>(data[0]);
        std::uint64_t ts = 0;
        std::memcpy(&ts, data.data() + 1, sizeof(std::uint64_t));
        if (type == HeartbeatMsgType::Ping && multiplexer_) {
            std::vector<std::uint8_t> pong(1 + sizeof(std::uint64_t));
            pong[0] = static_cast<std::uint8_t>(HeartbeatMsgType::Pong);
            std::memcpy(pong.data() + 1, &ts, sizeof(std::uint64_t));
            (void)multiplexer_->SendMessage(network::ChannelId::Heartbeat, pong);
        } else if (type == HeartbeatMsgType::Pong && heartbeat_) {
            heartbeat_->OnPongReceived(ts);
        }
    });

    // Канал Input
    multiplexer_->RegisterChannel(network::ChannelId::Input, [this](std::span<const std::uint8_t> data) {
        if (heartbeat_) heartbeat_->NotifyActivity();
        if (auto pkt = input::MasterCapture::Deserialize(data); pkt && host_injector_) {
            (void)host_injector_->ProcessPacket(*pkt);
        }
    });

    // Канал Clipboard
    multiplexer_->RegisterChannel(network::ChannelId::Clipboard, [this](std::span<const std::uint8_t> data) {
        if (auto payload = input::ClipboardSync::Deserialize(data); payload && clipboard_sync_) {
            (void)clipboard_sync_->WriteRemoteClipboard(*payload);
        }
    });

    // Канал Shell (ConPTY)
    multiplexer_->RegisterChannel(network::ChannelId::Shell, [this](std::span<const std::uint8_t> data) {
        if (data.empty()) return;
        const auto msg_type = static_cast<ShellMsgType>(data[0]);
        const auto body = data.subspan(1);

        if (msg_type == ShellMsgType::Input) {
            if (!conpty_session_) {
                conpty_session_ = std::make_unique<shell::ConPtySession>();
                if (conpty_session_->Start(L"powershell.exe", 120, 30)) {
                    stream_worker_ = std::make_unique<shell::StreamWorker>(*conpty_session_);
                    (void)stream_worker_->StartReading([this](std::span<const std::uint8_t> out_chunk) {
                        if (!multiplexer_) return;
                        std::vector<std::uint8_t> frame(1 + out_chunk.size());
                        frame[0] = static_cast<std::uint8_t>(ShellMsgType::Output);
                        std::memcpy(frame.data() + 1, out_chunk.data(), out_chunk.size());
                        (void)multiplexer_->SendMessage(network::ChannelId::Shell, frame);
                    });
                }
            }
            if (conpty_session_) {
                (void)conpty_session_->WriteInput(body);
            }
        } else if (msg_type == ShellMsgType::Resize && body.size() >= 4 && conpty_session_) {
            std::uint16_t cols = 120, rows = 30;
            std::memcpy(&cols, body.data(), 2);
            std::memcpy(&rows, body.data() + 2, 2);
            (void)conpty_session_->ResizeConsole(cols, rows);
        }
    });

    // Канал FileTrans
    multiplexer_->RegisterChannel(network::ChannelId::FileTrans, [this](std::span<const std::uint8_t> data) {
        if (data.empty()) return;
        const auto pkt_type = static_cast<fs::FsPacketType>(data[0]);
        if (pkt_type == fs::FsPacketType::ListDirRequest) {
            const std::string req_path(reinterpret_cast<const char*>(data.data() + 1), data.size() - 1);
            auto entries_res = fs::HostFsProvider::ListDirectory(req_path);
            std::vector<fs::FileEntry> entries = entries_res.value_or(std::vector<fs::FileEntry>{});
            auto serialized = fs::HostFsProvider::SerializeEntries(entries);

            const std::uint16_t path_len = static_cast<std::uint16_t>(req_path.size());
            std::vector<std::uint8_t> resp(1 + 2 + path_len + serialized.size());
            resp[0] = static_cast<std::uint8_t>(fs::FsPacketType::ListDirResponse);
            std::memcpy(resp.data() + 1, &path_len, 2);
            std::memcpy(resp.data() + 3, req_path.data(), path_len);
            std::memcpy(resp.data() + 3 + path_len, serialized.data(), serialized.size());

            if (multiplexer_) {
                (void)multiplexer_->SendMessage(network::ChannelId::FileTrans, resp);
            }
        } else if (transfer_engine_) {
            (void)transfer_engine_->HandleIncomingPacket(data);
        }
    });
}

void Orchestrator::SetupMasterChannels() {
    // Канал Heartbeat
    multiplexer_->RegisterChannel(network::ChannelId::Heartbeat, [this](std::span<const std::uint8_t> data) {
        if (heartbeat_) heartbeat_->NotifyActivity();
        if (data.size() < 1 + sizeof(std::uint64_t)) return;
        const auto type = static_cast<HeartbeatMsgType>(data[0]);
        std::uint64_t ts = 0;
        std::memcpy(&ts, data.data() + 1, sizeof(std::uint64_t));
        if (type == HeartbeatMsgType::Ping && multiplexer_) {
            std::vector<std::uint8_t> pong(1 + sizeof(std::uint64_t));
            pong[0] = static_cast<std::uint8_t>(HeartbeatMsgType::Pong);
            std::memcpy(pong.data() + 1, &ts, sizeof(std::uint64_t));
            (void)multiplexer_->SendMessage(network::ChannelId::Heartbeat, pong);
        } else if (type == HeartbeatMsgType::Pong && heartbeat_) {
            heartbeat_->OnPongReceived(ts);
        }
    });

    // Канал Video
    multiplexer_->RegisterChannel(network::ChannelId::Video, [this](std::span<const std::uint8_t> data) {
        if (heartbeat_) heartbeat_->NotifyActivity();
        if (heartbeat_) heartbeat_->NotifyActivity();
        if (!gpu_renderer_) return;
        if (!tile_encoder_) {
            tile_encoder_ = std::make_unique<video::TileEncoder>();
        }
        std::uint32_t scr_w = 0, scr_h = 0;
        auto batch_res = tile_encoder_->DeserializeAndDecodeBatch(data, scr_w, scr_h);
        if (batch_res) {
            for (const auto& tile : *batch_res) {
                gpu_renderer_->QueueTileUpdate(
                    scr_w,
                    scr_h,
                    tile.x,
                    tile.y,
                    tile.width,
                    tile.height,
                    tile.bgra_pixels
                );
            }
        }
    });

    // Канал Audio
    multiplexer_->RegisterChannel(network::ChannelId::Audio, [this](std::span<const std::uint8_t> data) {
        if (wasapi_player_) {
            (void)wasapi_player_->PushAudioPacket(data);
        }
    });

    // Канал Clipboard
    multiplexer_->RegisterChannel(network::ChannelId::Clipboard, [this](std::span<const std::uint8_t> data) {
        if (auto payload = input::ClipboardSync::Deserialize(data); payload && clipboard_sync_) {
            (void)clipboard_sync_->WriteRemoteClipboard(*payload);
        }
    });

    // Канал Shell
    multiplexer_->RegisterChannel(network::ChannelId::Shell, [this](std::span<const std::uint8_t> data) {
        if (data.size() > 1 && static_cast<ShellMsgType>(data[0]) == ShellMsgType::Output) {
            ansi_parser_.FeedData(data.subspan(1));
        }
    });

    // Канал FileTrans
    multiplexer_->RegisterChannel(network::ChannelId::FileTrans, [this](std::span<const std::uint8_t> data) {
        if (data.empty()) return;
        const auto pkt_type = static_cast<fs::FsPacketType>(data[0]);
        if (pkt_type == fs::FsPacketType::ListDirResponse && data.size() >= 3) {
            std::uint16_t path_len = 0;
            std::memcpy(&path_len, data.data() + 1, 2);
            if (data.size() >= 3 + path_len) {
                std::string path(reinterpret_cast<const char*>(data.data() + 3), path_len);
                auto entries = fs::HostFsProvider::DeserializeEntries(data.subspan(3 + path_len));
                if (entries) {
                    std::scoped_lock lock(remote_fs_mutex_);
                    cached_remote_path_ = std::move(path);
                    cached_remote_entries_ = std::move(*entries);
                }
            }
        } else if (transfer_engine_) {
            (void)transfer_engine_->HandleIncomingPacket(data);
        }
    });
}

void Orchestrator::HostVideoLoop(std::stop_token stop_token) {
    dxgi_capturer_ = std::make_unique<video::DxgiCapturer>();
    if (auto init = dxgi_capturer_->Initialize(); !init) {
        common::LogError(std::format("DXGI Initialize failed: {}", init.error()));
        return;
    }

    tile_encoder_ = std::make_unique<video::TileEncoder>();
    rate_controller_ = std::make_unique<video::RateController>();

    std::uint64_t frame_counter = 0;
    while (!stop_token.stop_requested() && state_.load(std::memory_order_acquire) == SessionState::Connected) {
        if ((frame_counter++ % 60) == 0 && tile_encoder_) {
            tile_encoder_->ResetCache();
        }
        const auto frame_start = std::chrono::steady_clock::now();

        video::CapturedFrame captured{};
        auto frame_res = dxgi_capturer_->CaptureFrame(captured, 16);
        if (!frame_res) {
            (void)dxgi_capturer_->ReinitializeOnDesktopSwitch();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        if (*frame_res && multiplexer_) {
            const int zstd_level = rate_controller_->GetZstdCompressionLevel();
            auto tiles_res = tile_encoder_->EncodeFrameTiles(captured, zstd_level);
            if (tiles_res && !tiles_res->empty()) {
                auto encoded_batch = video::TileEncoder::SerializeBatch(captured.width, captured.height, *tiles_res);
                const auto enc_end = std::chrono::steady_clock::now();
                const double encode_ms = std::chrono::duration<double, std::milli>(enc_end - frame_start).count();
                (void)multiplexer_->SendMessage(network::ChannelId::Video, encoded_batch);
                rate_controller_->RecordFrameSent(encoded_batch.size(), encode_ms);
                rate_controller_->UpdateNetworkMetrics(GetCurrentRttMs(), multiplexer_->GetPendingSendQueueSize());
            }
        }

        const std::uint32_t target_fps = rate_controller_->CalculateTargetFps();
        const auto frame_budget = std::chrono::microseconds(1'000'000 / (target_fps > 0 ? target_fps : 30));
        const auto elapsed = std::chrono::steady_clock::now() - frame_start;
        if (elapsed < frame_budget) {
            std::this_thread::sleep_for(frame_budget - elapsed);
        }
    }
}

void Orchestrator::FsTransferLoop(std::stop_token stop_token) {
    while (!stop_token.stop_requested() && state_.load(std::memory_order_acquire) == SessionState::Connected) {
        if (transfer_engine_ && transfer_engine_->ProcessNextChunk()) {
            continue;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

void Orchestrator::SendInputPacket(const input::InputPacket& pkt) {
    if (multiplexer_ && state_.load(std::memory_order_acquire) == SessionState::Connected) {
        auto bytes = input::MasterCapture::Serialize(pkt);
        (void)multiplexer_->SendMessage(network::ChannelId::Input, bytes);
    }
}

void Orchestrator::SendShellInput(std::string_view utf8_input) {
    if (!multiplexer_ || utf8_input.empty()) return;
    std::vector<std::uint8_t> pkt(1 + utf8_input.size());
    pkt[0] = static_cast<std::uint8_t>(ShellMsgType::Input);
    std::memcpy(pkt.data() + 1, utf8_input.data(), utf8_input.size());
    (void)multiplexer_->SendMessage(network::ChannelId::Shell, pkt);
}

void Orchestrator::SendShellResize(std::uint16_t cols, std::uint16_t rows) {
    ansi_parser_.Resize(cols, rows);
    if (!multiplexer_) return;
    std::vector<std::uint8_t> pkt(5);
    pkt[0] = static_cast<std::uint8_t>(ShellMsgType::Resize);
    std::memcpy(pkt.data() + 1, &cols, 2);
    std::memcpy(pkt.data() + 3, &rows, 2);
    (void)multiplexer_->SendMessage(network::ChannelId::Shell, pkt);
}

void Orchestrator::RequestRemoteDirectory(std::string_view path) {
    if (!multiplexer_) return;
    std::vector<std::uint8_t> pkt(1 + path.size());
    pkt[0] = static_cast<std::uint8_t>(fs::FsPacketType::ListDirRequest);
    std::memcpy(pkt.data() + 1, path.data(), path.size());
    (void)multiplexer_->SendMessage(network::ChannelId::FileTrans, pkt);
}

std::vector<fs::FileEntry> Orchestrator::GetCachedRemoteEntries() const {
    std::scoped_lock lock(remote_fs_mutex_);
    return cached_remote_entries_;
}

std::string Orchestrator::GetCachedRemotePath() const {
    std::scoped_lock lock(remote_fs_mutex_);
    return cached_remote_path_;
}

} // namespace rdp::app
