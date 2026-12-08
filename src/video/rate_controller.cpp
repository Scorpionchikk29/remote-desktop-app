#include "rmt/video/rate_controller.hpp"

#include <algorithm>

namespace rdp::video {

RateController::RateController(RateControllerConfig config)
    : config_(config),
      window_start_(std::chrono::steady_clock::now()),
      current_target_fps_(std::clamp(config.max_fps, 10u, 120u)),
      current_zstd_level_(3) {}

void RateController::SetConfig(const RateControllerConfig& config) {
    std::scoped_lock lock(mutex_);
    config_ = config;
}

std::uint64_t RateController::GetCurrentBitrateBps() const noexcept {
    std::scoped_lock lock(mutex_);
    return measured_bitrate_bps_;
}

void RateController::RecordFrameSent(std::size_t encoded_bytes, std::chrono::microseconds encode_duration) {
    std::scoped_lock lock(mutex_);
    bytes_in_window_ += encoded_bytes;
    avg_encode_time_ = encode_duration;
    RecomputeParameters();
}

void RateController::UpdateNetworkMetrics(std::uint32_t rtt_ms, std::size_t pending_tx_queue_size) {
    std::scoped_lock lock(mutex_);
    last_rtt_ms_ = rtt_ms;
    pending_tx_bytes_ = pending_tx_queue_size;
    RecomputeParameters();
}

void RateController::RecomputeParameters() {
    const std::uint32_t base_fps = std::clamp(config_.max_fps, 10u, 120u);
    if (pending_tx_bytes_ > 256 * 1024 || last_rtt_ms_ > 180) {
        current_target_fps_.store(std::max(config_.min_fps, base_fps / 3), std::memory_order_relaxed);
    } else if (pending_tx_bytes_ > 64 * 1024 || last_rtt_ms_ > 80) {
        current_target_fps_.store(std::max(15u, base_fps / 2), std::memory_order_relaxed);
    } else {
        current_target_fps_.store(base_fps, std::memory_order_relaxed);
    }

    if (avg_encode_time_ > std::chrono::milliseconds(14)) {
        current_zstd_level_.store(1, std::memory_order_relaxed);
    } else if (pending_tx_bytes_ > 128 * 1024 || last_rtt_ms_ > 100) {
        current_zstd_level_.store(5, std::memory_order_relaxed);
    } else {
        current_zstd_level_.store(3, std::memory_order_relaxed);
    }
}

std::uint32_t RateController::CalculateTargetFps() const noexcept {
    return current_target_fps_.load(std::memory_order_relaxed);
}

int RateController::GetZstdCompressionLevel() const noexcept {
    return current_zstd_level_.load(std::memory_order_relaxed);
}
#if 0
RateController::RateController(std::uint32_t base_fps, int base_zstd_level) noexcept
    : base_fps_(std::clamp(base_fps, 10u, 120u)),
      base_zstd_level_(std::clamp(base_zstd_level, 1, 9)),
      current_target_fps_(base_fps_),
      current_zstd_level_(base_zstd_level_) {}

void RateController::RecordFrameSent(std::size_t encoded_bytes, std::chrono::microseconds encode_duration) noexcept {
    std::scoped_lock lock(mutex_);
    last_frame_bytes_ = encoded_bytes;
    last_encode_time_ = encode_duration;
    Recalculate();
}

void RateController::UpdateNetworkMetrics(std::uint32_t rtt_ms, std::size_t pending_tx_queue_size) noexcept {
    std::scoped_lock lock(mutex_);
    rtt_ms_ = rtt_ms;
    pending_queue_ = pending_tx_queue_size;
    Recalculate();
}

void RateController::Recalculate() noexcept {
    // 1. Адаптация FPS при высокой задержке сети или росте очереди отправки
    if (pending_queue_ > 8 || rtt_ms_ > 180) {
        current_target_fps_ = std::max(10u, base_fps_ / 3);
    } else if (pending_queue_ > 3 || rtt_ms_ > 80) {
        current_target_fps_ = std::max(15u, base_fps_ / 2);
    } else {
        current_target_fps_ = base_fps_;
    }

    // 2. Адаптация уровня сжатия Zstd:
    // Если CPU тратит на кодирование > 14 мс, снижаем уровень сжатия для сохранения плавности.
    // Если сеть перегружена, а CPU свободен — усиливаем сжатие.
    if (last_encode_time_ > std::chrono::milliseconds(14)) {
        current_zstd_level_ = 1;
    } else if (pending_queue_ > 4 || rtt_ms_ > 100) {
        current_zstd_level_ = std::min(6, base_zstd_level_ + 2);
    } else {
        current_zstd_level_ = base_zstd_level_;
    }
}

std::uint32_t RateController::CalculateTargetFps() const noexcept {
    std::scoped_lock lock(mutex_);
    return current_target_fps_;
}

int RateController::GetZstdCompressionLevel() const noexcept {
    std::scoped_lock lock(mutex_);
    return current_zstd_level_;
}

std::chrono::milliseconds RateController::GetFrameInterval() const noexcept {
    const std::uint32_t fps = CalculateTargetFps();
    return std::chrono::milliseconds(1000 / std::max(1u, fps));
}

#endif
} // namespace rdp::video
