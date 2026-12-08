#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>

namespace rdp::video {

struct RateControllerConfig {
    std::uint32_t min_fps = 10;
    std::uint32_t max_fps = 60;
    std::uint64_t target_bitrate_bps = 15'000'000; // 15 Мбит/с по умолчанию
};

class RateController {
public:
    explicit RateController(RateControllerConfig config = {});

    void SetConfig(const RateControllerConfig& config);

    // Фиксация размера отправленного кадра и времени его кодирования
    void RecordFrameSent(std::size_t bytes_sent, std::chrono::microseconds encode_duration);
    void RecordFrameSent(std::size_t bytes_sent, double encode_ms) {
        RecordFrameSent(bytes_sent, std::chrono::microseconds(static_cast<std::int64_t>(encode_ms * 1000.0)));
    }

    // Обновление сетевых метрик от Heartbeat / сокета
    void UpdateNetworkMetrics(std::uint32_t rtt_ms, std::size_t pending_tx_bytes);

    // Текущая рекомендуемая частота кадров
    [[nodiscard]] std::uint32_t CalculateTargetFps() const noexcept;

    // Рекомендуемый уровень сжатия Zstd (1 — максимально быстро, 9 — сильнее сжатие)
    [[nodiscard]] int GetZstdCompressionLevel() const noexcept;

    // Рекомендуемый интервал между кадрами для цикла захвата
    [[nodiscard]] std::chrono::milliseconds GetFrameInterval() const noexcept;

    // Текущий измеренный исходящий битрейт (бит/с)
    [[nodiscard]] std::uint64_t GetCurrentBitrateBps() const noexcept;

private:
    void RecomputeParameters();

    mutable std::mutex mutex_;
    RateControllerConfig config_;

    std::chrono::steady_clock::time_point window_start_;
    std::uint64_t bytes_in_window_ = 0;
    std::uint64_t measured_bitrate_bps_ = 0;

    std::uint32_t last_rtt_ms_ = 0;
    std::size_t pending_tx_bytes_ = 0;
    std::chrono::microseconds avg_encode_time_{0};

    std::atomic<std::uint32_t> current_target_fps_{60};
    std::atomic<int> current_zstd_level_{3};
};

} // namespace rdp::video
