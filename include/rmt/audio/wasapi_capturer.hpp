#pragma once

#include <atomic>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace rdp::audio {

inline constexpr std::uint32_t kAudioSampleRate = 48000;
inline constexpr std::uint16_t kAudioChannels   = 2;
inline constexpr std::uint32_t kOpusFrameMs     = 20;
inline constexpr std::size_t   kOpusFrameSamples = (kAudioSampleRate * kOpusFrameMs) / 1000; // 960 сэмплов на канал

using EncodedAudioCallback = std::function<void(std::span<const std::uint8_t> opus_packet)>;

class WasapiCapturer {
public:
    WasapiCapturer();
    ~WasapiCapturer();

    WasapiCapturer(const WasapiCapturer&) = delete;
    WasapiCapturer& operator=(const WasapiCapturer&) = delete;

    // Инициализация WASAPI Loopback устройства и энкодера Opus (48 кГц, стерео)
    [[nodiscard]] std::expected<void, std::string> InitializeLoopback(std::int32_t opus_bitrate = 64000);

    // Запуск и остановка фонового потока захвата системного звука
    [[nodiscard]] std::expected<void, std::string> StartCapture(EncodedAudioCallback on_packet);
    void StopCapture();

    // Прямое кодирование чанка PCM (float32 interleaved, 48 кГц, стерео)
    [[nodiscard]] std::expected<std::vector<std::uint8_t>, std::string> EncodeAudioChunk(
        std::span<const float> pcm_samples
    );

    [[nodiscard]] bool IsCapturing() const noexcept { return capturing_.load(std::memory_order_acquire); }

private:
    void CaptureLoop(std::stop_token stop_token);

    struct Impl;
    std::unique_ptr<Impl> impl_;

    EncodedAudioCallback packet_callback_;
    std::jthread capture_thread_;
    std::atomic<bool> capturing_{false};
};

} // namespace rdp::audio
