#include "rmt/video/tile_encoder.hpp"

#include <algorithm>
#include <cstring>
#include <format>

#include <zstd.h>

namespace rdp::video {

namespace {

template <typename T>
void WritePod(std::vector<std::uint8_t>& out, const T& val) {
    const auto* ptr = reinterpret_cast<const std::uint8_t*>(&val);
    out.insert(out.end(), ptr, ptr + sizeof(T));
}

template <typename T>
bool ReadPod(std::span<const std::uint8_t>& in, T& out_val) {
    if (in.size() < sizeof(T)) {
        return false;
    }
    std::memcpy(&out_val, in.data(), sizeof(T));
    in = in.subspan(sizeof(T));
    return true;
}

bool IntersectsAnyDirtyRect(const Rect& tile_rect, std::span<const Rect> dirty_rects) noexcept {
    for (const auto& d : dirty_rects) {
        if (tile_rect.left < d.right && tile_rect.right > d.left &&
            tile_rect.top < d.bottom && tile_rect.bottom > d.top) {
            return true;
        }
    }
    return false;
}

} // namespace

TileEncoder::TileEncoder(std::uint32_t tile_size)
    : tile_size_(tile_size > 0 ? tile_size : kDefaultTileSize) {
    scratch_tile_buffer_.resize(static_cast<std::size_t>(tile_size_) * tile_size_ * 4);
}

void TileEncoder::ResetCache() {
    previous_tile_hashes_.clear();
}

std::uint64_t TileEncoder::ComputeTileHash(std::span<const std::uint8_t> tile_bgra) noexcept {
    // Быстрый 64-битный FNV-1a хэш с шагом по 8 байт
    constexpr std::uint64_t kOffsetBasis = 14695981039346656037ULL;
    constexpr std::uint64_t kPrime = 1099511628211ULL;

    std::uint64_t hash = kOffsetBasis;
    const std::size_t qwords = tile_bgra.size() / 8;
    const auto* ptr64 = reinterpret_cast<const std::uint64_t*>(tile_bgra.data());

    for (std::size_t i = 0; i < qwords; ++i) {
        hash ^= ptr64[i];
        hash *= kPrime;
    }

    for (std::size_t i = qwords * 8; i < tile_bgra.size(); ++i) {
        hash ^= tile_bgra[i];
        hash *= kPrime;
    }

    return hash;
}

std::expected<std::vector<std::uint8_t>, std::string> TileEncoder::CompressZstd(
    std::span<const std::uint8_t> raw_data,
    int level
) {
    const std::size_t max_dst_size = ZSTD_compressBound(raw_data.size());
    std::vector<std::uint8_t> compressed(max_dst_size);

    const std::size_t compressed_size = ZSTD_compress(
        compressed.data(),
        compressed.size(),
        raw_data.data(),
        raw_data.size(),
        std::clamp(level, 1, 19)
    );

    if (ZSTD_isError(compressed_size)) {
        return std::unexpected(std::format("ZSTD_compress failed: {}", ZSTD_getErrorName(compressed_size)));
    }

    compressed.resize(compressed_size);
    return compressed;
}

std::expected<std::vector<std::uint8_t>, std::string> TileEncoder::DecompressZstd(
    std::span<const std::uint8_t> compressed_data,
    std::size_t expected_raw_size
) {
    std::vector<std::uint8_t> decompressed(expected_raw_size);
    const std::size_t actual_size = ZSTD_decompress(
        decompressed.data(),
        decompressed.size(),
        compressed_data.data(),
        compressed_data.size()
    );

    if (ZSTD_isError(actual_size)) {
        return std::unexpected(std::format("ZSTD_decompress failed: {}", ZSTD_getErrorName(actual_size)));
    }
    if (actual_size != expected_raw_size) {
        return std::unexpected("Размер распакованного тайла не совпадает с ожидаемым.");
    }

    return decompressed;
}

std::expected<std::vector<EncodedTile>, std::string> TileEncoder::EncodeFrameTiles(
    const CapturedFrame& frame,
    int zstd_compression_level
) {
    std::vector<EncodedTile> encoded_tiles;
    if (frame.width == 0 || frame.height == 0 || frame.bgra_pixels.empty()) {
        return encoded_tiles;
    }

    const std::uint32_t cols = (frame.width + tile_size_ - 1) / tile_size_;
    const std::uint32_t rows = (frame.height + tile_size_ - 1) / tile_size_;

    for (std::uint32_t row = 0; row < rows; ++row) {
        for (std::uint32_t col = 0; col < cols; ++col) {
            const std::uint32_t x = col * tile_size_;
            const std::uint32_t y = row * tile_size_;
            const std::uint32_t w = std::min(tile_size_, frame.width - x);
            const std::uint32_t h = std::min(tile_size_, frame.height - y);

            const Rect tile_rect{
                static_cast<std::int32_t>(x),
                static_cast<std::int32_t>(y),
                static_cast<std::int32_t>(x + w),
                static_cast<std::int32_t>(y + h)
            };

            if (!frame.is_full_frame && !IntersectsAnyDirtyRect(tile_rect, frame.dirty_rects)) {
                continue;
            }

            // Копируем пиксели тайла в непрерывный буфер
            const std::size_t tile_bytes = static_cast<std::size_t>(w) * h * 4;
            if (scratch_tile_buffer_.size() < tile_bytes) {
                scratch_tile_buffer_.resize(tile_bytes);
            }

            const std::size_t tile_stride = static_cast<std::size_t>(w) * 4;
            for (std::uint32_t ty = 0; ty < h; ++ty) {
                const std::size_t src_offset = static_cast<std::size_t>(y + ty) * frame.stride + static_cast<std::size_t>(x) * 4;
                std::memcpy(
                    scratch_tile_buffer_.data() + ty * tile_stride,
                    frame.bgra_pixels.data() + src_offset,
                    tile_stride
                );
            }

            const std::span<const std::uint8_t> tile_span(scratch_tile_buffer_.data(), tile_bytes);
            const std::uint32_t tile_id = (row << 16) | col;
            const std::uint64_t new_hash = ComputeTileHash(tile_span);

            auto it = previous_tile_hashes_.find(tile_id);
            if (!frame.is_full_frame && it != previous_tile_hashes_.end() && it->second == new_hash) {
                continue; // Содержимое тайла идентично предыдущему
            }

            auto compressed = CompressZstd(tile_span, zstd_compression_level);
            if (!compressed) {
                return std::unexpected(compressed.error());
            }

            previous_tile_hashes_[tile_id] = new_hash;

            encoded_tiles.push_back(EncodedTile{
                .x = static_cast<std::uint16_t>(x),
                .y = static_cast<std::uint16_t>(y),
                .width = static_cast<std::uint16_t>(w),
                .height = static_cast<std::uint16_t>(h),
                .compressed_payload = std::move(*compressed)
            });
        }
    }

    return encoded_tiles;
}

std::vector<std::uint8_t> TileEncoder::SerializeBatch(
    std::uint32_t screen_width,
    std::uint32_t screen_height,
    std::span<const EncodedTile> tiles
) {
    std::vector<std::uint8_t> buffer;
    buffer.reserve(12 + tiles.size() * 1024);

    WritePod(buffer, screen_width);
    WritePod(buffer, screen_height);
    const auto tile_count = static_cast<std::uint32_t>(tiles.size());
    WritePod(buffer, tile_count);

    for (const auto& tile : tiles) {
        WritePod(buffer, tile.x);
        WritePod(buffer, tile.y);
        WritePod(buffer, tile.width);
        WritePod(buffer, tile.height);
        const auto payload_size = static_cast<std::uint32_t>(tile.compressed_payload.size());
        WritePod(buffer, payload_size);
        buffer.insert(buffer.end(), tile.compressed_payload.begin(), tile.compressed_payload.end());
    }

    return buffer;
}

std::expected<std::vector<DecodedTile>, std::string> TileEncoder::DeserializeAndDecodeBatch(
    std::span<const std::uint8_t> packet_data,
    std::uint32_t& out_screen_width,
    std::uint32_t& out_screen_height
) {
    std::uint32_t tile_count = 0;
    if (!ReadPod(packet_data, out_screen_width) ||
        !ReadPod(packet_data, out_screen_height) ||
        !ReadPod(packet_data, tile_count)) {
        return std::unexpected("Повреждён заголовок видеопакета.");
    }

    std::vector<DecodedTile> tiles;
    tiles.reserve(tile_count);

    for (std::uint32_t i = 0; i < tile_count; ++i) {
        DecodedTile tile;
        std::uint32_t payload_size = 0;

        if (!ReadPod(packet_data, tile.x) ||
            !ReadPod(packet_data, tile.y) ||
            !ReadPod(packet_data, tile.width) ||
            !ReadPod(packet_data, tile.height) ||
            !ReadPod(packet_data, payload_size)) {
            return std::unexpected("Неожиданный конец видеопакета при чтении заголовка тайла.");
        }

        if (packet_data.size() < payload_size) {
            return std::unexpected("Недостаточно данных для полезной нагрузки тайла.");
        }

        const std::span<const std::uint8_t> compressed = packet_data.subspan(0, payload_size);
        packet_data = packet_data.subspan(payload_size);

        const std::size_t raw_size = static_cast<std::size_t>(tile.width) * tile.height * 4;
        auto decompressed = DecompressZstd(compressed, raw_size);
        if (!decompressed) {
            return std::unexpected(decompressed.error());
        }

        tile.bgra_pixels = std::move(*decompressed);
        tiles.push_back(std::move(tile));
    }

    return tiles;
}

} // namespace rdp::video
