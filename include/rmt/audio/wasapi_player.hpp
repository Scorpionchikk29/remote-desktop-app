#pragma once

#include <atomic>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace rdp::audio {

class WasapiPlayer {
public:
    WasapiPlayer();
    ~WasapiPlayer();

    WasapiPlayer(const WasapiPlayer&) = delete;
    WasapiPlayer& operator=(const WasapiPlayer&) = delete;

    // Инициализация устройства вывода WASAPI и декодера Opus (48 кГц, стерео)
    [[nodiscard]] std::expected<void, std::string> InitializePlayback();

    // Запуск и остановка фонового потока воспроизведения
    [[nodiscard]] std::expected<void, std::string> StartPlayback();
    void StopPlayback();
    void Stop() { StopPlayback(); }

    // Декодирование входящего пакета Opus и добавление в кольцевой буфер воспроизведения
    [[nodiscard]] std::expected<void, std::string> PushAudioPacket(std::span<const std::uint8_t> opus_packet);

    // Управление громкостью (0.0f .. 1.0f) и режимом без звука
    void SetVolume(float volume) noexcept;
    [[nodiscard]] float GetVolume() const noexcept { return volume_.load(std::memory_order_relaxed); }

    void SetMute(bool muted) noexcept { muted_.store(muted, std::memory_order_relaxed); }
    [[nodiscard]] bool IsMuted() const noexcept { return muted_.load(std::memory_order_relaxed); }

private:
    void PlaybackLoop(std::stop_token stop_token);

    struct Impl;
    std::unique_ptr<Impl> impl_;

    std::mutex buffer_mutex_;
    std::vector<float> ring_buffer_;
    std::size_t read_pos_ = 0;
    std::size_t write_pos_ = 0;
    std::size_t available_samples_ = 0;

    std::jthread playback_thread_;
    std::atomic<bool> playing_{false};
    std::atomic<float> volume_{1.0f};
    std::atomic<bool> muted_{false};
};

} // namespace rdp::audio
